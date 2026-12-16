//===- MIDLProxyEmitter.cpp - COM proxy/stub & RPC stub C emitter ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MIDLAST.h"
#include "MIDLTypeLayout.h"

#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <optional>
#include <set>
#include <utility>

using namespace llvm;
using namespace llvm::midl;

namespace {

//===----------------------------------------------------------------------===//
// NDR20 & NDR64 Format Characters
//===----------------------------------------------------------------------===//

enum NdrFormatChar : uint8_t {
  FC_BYTE = 0x01,
  FC_CHAR = 0x02,
  FC_SMALL = 0x03,
  FC_USMALL = 0x04,
  FC_WCHAR = 0x05,
  FC_SHORT = 0x06,
  FC_USHORT = 0x07,
  FC_LONG = 0x08,
  FC_ULONG = 0x09,
  FC_FLOAT = 0x0A,
  FC_HYPER = 0x0B,
  FC_DOUBLE = 0x0C,
  FC_ENUM16 = 0x0D,
  FC_ENUM32 = 0x0E,
  FC_ERROR_STATUS_T = 0x10,
  FC_RP = 0x11,
  FC_UP = 0x12,
  FC_OP = 0x13,
  FC_FP = 0x14,
  FC_STRUCT = 0x15,
  FC_PSTRUCT = 0x16,
  FC_BOGUS_STRUCT = 0x1A,
  FC_CARRAY = 0x1B,
  FC_CVARRAY = 0x1C,
  FC_SMFARRAY = 0x1D,
  FC_LGFARRAY = 0x1E,
  FC_C_CSTRING = 0x22,
  FC_C_WSTRING = 0x25,
  FC_ENCAPSULATED_UNION = 0x2A,
  FC_NON_ENCAPSULATED_UNION = 0x2B,
  FC_IP = 0x2F,
  FC_BIND_CONTEXT = 0x30,
  FC_BIND_PRIMITIVE = 0x32,
  FC_AUTO_HANDLE = 0x33,
  FC_POINTER = 0x36,
  FC_STRUCTPAD1 = 0x3D,
  FC_NO_REPEAT = 0x46,
  FC_PP = 0x4B,
  FC_EMBEDDED_COMPLEX = 0x4C,
  FC_DEREFERENCE = 0x54,
  FC_ADD_1 = 0x57,
  FC_CALLBACK = 0x59,
  FC_CONSTANT_IID = 0x5A,
  FC_END = 0x5B,
  FC_PAD = 0x5C,
  FC_USER_MARSHAL = 0xB4,
};

enum Ndr64FormatChar : uint8_t {
  FC64_INT8 = 0x01,
  FC64_INT16 = 0x02,
  FC64_INT32 = 0x03,
  FC64_INT64 = 0x04,
  FC64_UINT8 = 0x05,
  FC64_UINT16 = 0x06,
  FC64_UINT32 = 0x07,
  FC64_UINT64 = 0x08,
  FC64_FLOAT32 = 0x0B,
  FC64_FLOAT64 = 0x0C,
  FC64_CHAR = 0x10,
  FC64_WCHAR = 0x11,
  FC64_ERROR_STATUS_T = 0x13,
  FC64_POINTER = 0x14,
  FC64_RP = 0x20,
  FC64_UP = 0x21,
  FC64_OP = 0x22,
  FC64_FP = 0x23,
  FC64_IP = 0x24,
  FC64_STRUCT = 0x30,
  FC64_PSTRUCT = 0x31,
  FC64_BOGUS_STRUCT = 0x34,
  FC64_FIX_ARRAY = 0x40,
  FC64_CONF_ARRAY = 0x41,
  FC64_CONFVAR_ARRAY = 0x42,
  FC64_ENCAPSULATED_UNION = 0x50,
  FC64_NON_ENCAPSULATED_UNION = 0x51,
  FC64_CONF_CHAR_STRING = 0x63,
  FC64_CONF_WCHAR_STRING = 0x64,
  FC64_BIND_CONTEXT = 0x70,
  FC64_BIND_PRIMITIVE = 0x72,
  FC64_NO_REPEAT = 0x80,
  FC64_MEMPAD = 0x90,
  FC64_EMBEDDED_COMPLEX = 0x91,
  FC64_END = 0x93,
  FC64_USER_MARSHAL = 0xA2,
};

static constexpr StringLiteral kNdr20SyntaxInit =
    "{{0x8A885D04,0x1CEB,0x11C9,{0x9F,0xE8,0x08,0x00,0x2B,0x10,0x48,0x60}},{2,0}}";
static constexpr StringLiteral kNdr64SyntaxInit =
    "{{0x71710533,0xBEBA,0x4937,{0x83,0x19,0xB5,0xDB,0xEF,0x9C,0xCC,0x36}},{1,0}}";

static bool isNdr64Enabled(const MidlOptions &Opts) {
  if (getPointerSize(Opts.Env) != 8)
    return false;
  StringRef P(Opts.Protocol);
  return P.equals_insensitive("all") || P.equals_insensitive("ndr64");
}

static std::string sanitizeCIdent(StringRef S) {
  std::string Out;
  Out.reserve(S.size());
  for (char C : S) {
    if (std::isalnum(static_cast<unsigned char>(C)) || C == '_')
      Out.push_back(C);
    else
      Out.push_back('_');
  }
  if (Out.empty() || std::isdigit(static_cast<unsigned char>(Out[0])))
    Out.insert(Out.begin(), '_');
  return Out;
}

static StringRef ndr20BaseCType(uint8_t FC) {
  switch (FC) {
  case FC_BYTE:
  case FC_USMALL:
    return "unsigned char";
  case FC_CHAR:
  case FC_SMALL:
    return "signed char";
  case FC_SHORT:
    return "short";
  case FC_USHORT:
  case FC_WCHAR:
    return "unsigned short";
  case FC_ULONG:
    return "unsigned long";
  case FC_HYPER:
    return "__int64";
  default:
    return "long";
  }
}

//===----------------------------------------------------------------------===//
// Shared Type Resolution & Layout Index
//===----------------------------------------------------------------------===//

struct ResolvedType {
  TypeRef Effective;
  bool IsContextHandle = false;
  std::string ContextHandleName;
  bool IsUserMarshal = false;
  std::string UserMarshalLocalName;
  TypeRef UserMarshalWireType;
  bool IsInterfacePtr = false;
  Guid InterfaceGuid;
  const StructDecl *Struct = nullptr;
  const EnumDecl *Enum = nullptr;
};

struct CorrTarget {
  std::string Name;
  uint32_t Offset = 0; // Stack offset (param) or byte offset (field)
  uint8_t Ndr20BaseFC = FC_ULONG;
  uint8_t Ndr64BaseFC = FC64_UINT32;
  bool IsField = false;
};

struct CorrScope {
  bool IsStructFieldScope = false;
  bool FieldIsPointerToArray = false;
  uint32_t CurrentFieldOffset = 0;
  std::vector<CorrTarget> Entries;

  const CorrTarget *find(StringRef Name) const {
    for (const auto &E : Entries)
      if (E.Name == Name)
        return &E;
    return nullptr;
  }
};

struct ParsedCorrExpr {
  bool IsDeref = false;
  std::string Ident;
};

static ParsedCorrExpr parseCorrExpr(StringRef Raw) {
  StringRef S = Raw.trim();
  while (S.size() >= 2 && S.front() == '(' && S.back() == ')')
    S = S.drop_front().drop_back().trim();
  bool IsDeref = false;
  if (S.consume_front("*")) {
    IsDeref = true;
    S = S.trim();
  }
  while (S.size() >= 2 && S.front() == '(' && S.back() == ')')
    S = S.drop_front().drop_back().trim();
  // Strip any leading/trailing arithmetic or whitespace to extract identifier.
  size_t End = 0;
  while (End < S.size() &&
         (std::isalnum(static_cast<unsigned char>(S[End])) || S[End] == '_'))
    ++End;
  return {IsDeref, S.slice(0, End).str()};
}

static uint8_t mapNdr20BaseType(const TypeRef &T) {
  StringRef B = T.BaseName;
  if (B == "error_status_t")
    return FC_ERROR_STATUS_T;
  if (B == "byte" || B == "BYTE" || B == "UInt8" || B == "boolean" ||
      B == "Boolean")
    return FC_BYTE;
  if (B == "char" || B == "CHAR" || B == "Int8")
    return T.IsUnsigned ? FC_BYTE : FC_CHAR;
  if (B == "small")
    return T.IsUnsigned ? FC_USMALL : FC_SMALL;
  if (B == "wchar_t" || B == "WCHAR" || B == "OLECHAR" || B == "Char")
    return FC_WCHAR;
  if (B == "short" || B == "SHORT" || B == "INT16" || B == "Int16" ||
      B == "VARIANT_BOOL")
    return T.IsUnsigned ? FC_USHORT : FC_SHORT;
  if (B == "WORD" || B == "USHORT" || B == "UINT16" || B == "UInt16")
    return FC_USHORT;
  if (B == "float" || B == "FLOAT" || B == "Single")
    return FC_FLOAT;
  if (B == "double" || B == "DOUBLE" || B == "Double" || B == "DATE")
    return FC_DOUBLE;
  if (B == "hyper" || B == "__int64" || B == "long long" || B == "INT64" ||
      B == "UINT64" || B == "Int64" || B == "UInt64" || B == "CY" ||
      B == "CURRENCY")
    return FC_HYPER;
  if (B == "ULONG" || B == "DWORD" || B == "UINT" || B == "UINT32" ||
      B == "UInt32" || B == "LCID")
    return FC_ULONG;
  return T.IsUnsigned ? FC_ULONG : FC_LONG;
}

static uint8_t mapNdr64BaseType(const TypeRef &T) {
  StringRef B = T.BaseName;
  if (B == "error_status_t")
    return FC64_ERROR_STATUS_T;
  if (B == "byte" || B == "BYTE" || B == "UInt8" || B == "boolean" ||
      B == "Boolean")
    return FC64_UINT8;
  if (B == "char" || B == "CHAR")
    return T.IsUnsigned ? FC64_UINT8 : FC64_CHAR;
  if (B == "small" || B == "Int8")
    return T.IsUnsigned ? FC64_UINT8 : FC64_INT8;
  if (B == "wchar_t" || B == "WCHAR" || B == "OLECHAR" || B == "Char")
    return FC64_WCHAR;
  if (B == "short" || B == "SHORT" || B == "INT16" || B == "Int16" ||
      B == "VARIANT_BOOL")
    return T.IsUnsigned ? FC64_UINT16 : FC64_INT16;
  if (B == "WORD" || B == "USHORT" || B == "UINT16" || B == "UInt16")
    return FC64_UINT16;
  if (B == "float" || B == "FLOAT" || B == "Single")
    return FC64_FLOAT32;
  if (B == "double" || B == "DOUBLE" || B == "Double" || B == "DATE")
    return FC64_FLOAT64;
  if (B == "hyper" || B == "__int64" || B == "long long" || B == "INT64" ||
      B == "Int64" || B == "CY" || B == "CURRENCY")
    return T.IsUnsigned ? FC64_UINT64 : FC64_INT64;
  if (B == "UINT64" || B == "UInt64")
    return FC64_UINT64;
  if (B == "ULONG" || B == "DWORD" || B == "UINT" || B == "UINT32" ||
      B == "UInt32" || B == "LCID")
    return FC64_UINT32;
  return T.IsUnsigned ? FC64_UINT32 : FC64_INT32;
}

static bool isAnsiCharBase(StringRef B) {
  return B == "char" || B == "CHAR" || B == "byte" || B == "BYTE" ||
         B == "small";
}

struct NdrTypeIndex {
  const MIDLUnit &Unit;
  uint32_t PtrSize = 8;
  uint32_t PackAlign = 8;
  MIDLTypeLayout Layout;

  StringMap<const TypedefDecl *> Typedefs;
  StringMap<const StructDecl *> Structs;
  StringMap<const EnumDecl *> Enums;
  StringMap<const InterfaceDecl *> Interfaces;

  NdrTypeIndex(const MIDLUnit &Unit, uint32_t PtrSize, uint32_t PackAlign)
      : Unit(Unit), PtrSize(PtrSize), PackAlign(PackAlign ? PackAlign : 8),
        Layout(Unit, PtrSize, PackAlign) {
    auto addTD = [&](const TypedefDecl &TD) {
      if (!TD.Name.empty())
        Typedefs[TD.Name] = &TD;
    };
    auto addS = [&](const StructDecl &S) {
      if (!S.Name.empty())
        Structs[S.Name] = &S;
      if (!S.TypedefName.empty())
        Structs[S.TypedefName] = &S;
    };
    auto addE = [&](const EnumDecl &E) {
      if (!E.Name.empty())
        Enums[E.Name] = &E;
      if (!E.TypedefName.empty())
        Enums[E.TypedefName] = &E;
    };
    auto addI = [&](const InterfaceDecl &I) {
      if (!I.Name.empty() && (!I.IsForwardDecl || !Interfaces.count(I.Name)))
        Interfaces[I.Name] = &I;
    };

    for (const auto &TD : Unit.Typedefs)
      addTD(TD);
    for (const auto &S : Unit.Structs)
      addS(S);
    for (const auto &E : Unit.Enums)
      addE(E);
    for (const auto &I : Unit.Interfaces)
      addI(I);
    for (const auto &L : Unit.Libraries) {
      for (const auto &TD : L.Typedefs)
        addTD(TD);
      for (const auto &S : L.Structs)
        addS(S);
      for (const auto &E : L.Enums)
        addE(E);
      for (const auto &I : L.Interfaces)
        addI(I);
    }
  }

  static uint8_t getDefaultPtrFC(const InterfaceDecl &Itf) {
    if (auto PD = Itf.Attrs.getFirstArg("pointer_default")) {
      StringRef S = StringRef(*PD).trim();
      if (S.equals_insensitive("ref"))
        return FC_RP;
      if (S.equals_insensitive("ptr"))
        return FC_FP;
    }
    return FC_UP;
  }

  static uint8_t getAttrPtrFC(const AttributeList &Attrs, uint8_t DefaultFC) {
    if (Attrs.has("ref"))
      return FC_RP;
    if (Attrs.has("unique"))
      return FC_UP;
    if (Attrs.has("ptr"))
      return FC_FP;
    return DefaultFC;
  }

  static uint8_t ndr20PtrToNdr64(uint8_t FC) {
    switch (FC) {
    case FC_RP:
      return FC64_RP;
    case FC_UP:
      return FC64_UP;
    case FC_OP:
      return FC64_OP;
    case FC_FP:
      return FC64_FP;
    default:
      return FC64_UP;
    }
  }

  ResolvedType resolve(const TypeRef &Raw) const {
    ResolvedType Out;
    Out.Effective = Raw;

    // Built-in COM user_marshal types.
    if (Raw.IsSafeArray) {
      Out.IsUserMarshal = true;
      Out.UserMarshalLocalName = "LPSAFEARRAY";
      Out.UserMarshalWireType.BaseName = "long";
      return Out;
    }

    std::set<std::string> Visited;
    while (true) {
      StringRef B = Out.Effective.BaseName;
      if (B == "BSTR" || B == "VARIANT" || B == "HWND" || B == "LPSAFEARRAY") {
        Out.IsUserMarshal = true;
        Out.UserMarshalLocalName = B.str();
        Out.UserMarshalWireType.BaseName = "long";
        return Out;
      }
      if (B == "LPWSTR" || B == "LPCWSTR" || B == "LPOLESTR" ||
          B == "LPCOLESTR") {
        Out.Effective.BaseName = "wchar_t";
        Out.Effective.PointerDepth += 1;
        break;
      }
      if (B == "LPSTR" || B == "LPCSTR") {
        Out.Effective.BaseName = "char";
        Out.Effective.PointerDepth += 1;
        break;
      }
      if (B == "IUnknown") {
        Out.IsInterfacePtr = true;
        Out.InterfaceGuid =
            Guid::parse("00000000-0000-0000-C000-000000000046").value();
        return Out;
      }
      if (B == "IDispatch") {
        Out.IsInterfacePtr = true;
        Out.InterfaceGuid =
            Guid::parse("00020400-0000-0000-C000-000000000046").value();
        return Out;
      }
      if (B == "IInspectable") {
        Out.IsInterfacePtr = true;
        Out.InterfaceGuid =
            Guid::parse("AF86E2E0-B12D-4C6A-9C5A-D7AA65101E90").value();
        return Out;
      }
      if (auto IIt = Interfaces.find(B);
          IIt != Interfaces.end() && IIt->second->isObjectInterface()) {
        Out.IsInterfacePtr = true;
        Out.InterfaceGuid = IIt->second->Attrs.getUuid().value_or(Guid{});
        return Out;
      }

      auto TDIt = Typedefs.find(B);
      if (TDIt == Typedefs.end() || !Visited.insert(B.str()).second)
        break;
      const TypedefDecl *TD = TDIt->second;

      if (TD->Attrs.has("context_handle")) {
        Out.IsContextHandle = true;
        Out.ContextHandleName = TD->Name;
        return Out;
      }
      if (auto Wire = TD->Attrs.getFirstArg("wire_marshal")) {
        Out.IsUserMarshal = true;
        Out.UserMarshalLocalName = TD->Name;
        Out.UserMarshalWireType.BaseName = *Wire;
        return Out;
      }
      if (auto Local = TD->Attrs.getFirstArg("user_marshal")) {
        Out.IsUserMarshal = true;
        Out.UserMarshalLocalName = *Local;
        Out.UserMarshalWireType = TD->Underlying;
        return Out;
      }

      TypeRef Next = TD->Underlying;
      Next.PointerDepth += Out.Effective.PointerDepth;
      if (!Out.Effective.ArrayDims.empty()) {
        Next.IsArray = true;
        Next.ArrayDims.insert(Next.ArrayDims.end(),
                              Out.Effective.ArrayDims.begin(),
                              Out.Effective.ArrayDims.end());
      }
      Out.Effective = std::move(Next);
    }

    if (auto SIt = Structs.find(Out.Effective.BaseName);
        SIt != Structs.end()) {
      Out.Struct = SIt->second;
      if (Out.Struct->Attrs.has("user_marshal")) {
        Out.IsUserMarshal = true;
        Out.UserMarshalLocalName =
            Out.Struct->Attrs.getFirstArg("user_marshal").value_or(
                Out.Struct->effectiveName());
        Out.UserMarshalWireType.BaseName = "long";
      } else if (auto Wire = Out.Struct->Attrs.getFirstArg("wire_marshal")) {
        Out.IsUserMarshal = true;
        Out.UserMarshalLocalName = Out.Struct->effectiveName();
        Out.UserMarshalWireType.BaseName = *Wire;
      }
    } else if (auto EIt = Enums.find(Out.Effective.BaseName);
               EIt != Enums.end()) {
      Out.Enum = EIt->second;
    }

    return Out;
  }

  uint32_t parseArrayElementCount(const TypeRef &T) const {
    return MIDLTypeLayout::parseArrayElementCount(T);
  }

  std::pair<uint32_t, uint32_t> computeSizeAndAlign(const TypeRef &Raw) const {
    return Layout.computeSizeAndAlign(Raw);
  }

  std::pair<uint32_t, uint32_t>
  computeStructSizeAndAlign(const StructDecl &SD) const {
    return Layout.computeStructSizeAndAlign(SD);
  }

  std::vector<uint32_t> computeStructFieldOffsets(const StructDecl &SD) const {
    return Layout.computeStructFieldOffsets(SD);
  }

  CorrScope buildStructFieldScope(const StructDecl &SD) const {
    CorrScope Scope;
    Scope.IsStructFieldScope = true;
    auto Offs = computeStructFieldOffsets(SD);
    for (size_t I = 0; I < SD.Fields.size(); ++I) {
      const auto &F = SD.Fields[I];
      ResolvedType R = resolve(F.Type);
      Scope.Entries.push_back({F.Name, Offs[I],
                               R.Enum ? static_cast<uint8_t>(FC_ENUM32)
                                      : mapNdr20BaseType(R.Effective),
                               R.Enum ? static_cast<uint8_t>(FC64_INT32)
                                      : mapNdr64BaseType(R.Effective),
                               /*IsField=*/true});
    }
    return Scope;
  }

  static bool hasStringAttr(const TypeRef &Raw, const AttributeList &Attrs) {
    if (Attrs.has("string"))
      return true;
    StringRef B = Raw.BaseName;
    return B == "LPWSTR" || B == "LPCWSTR" || B == "LPSTR" || B == "LPCSTR" ||
           B == "LPOLESTR" || B == "LPCOLESTR";
  }

  static bool isSimpleScalar(const ResolvedType &R,
                             const AttributeList &Attrs) {
    if (R.IsContextHandle || R.IsUserMarshal || R.IsInterfacePtr || R.Struct)
      return false;
    if (R.Effective.PointerDepth > 0 || !R.Effective.ArrayDims.empty())
      return false;
    if (Attrs.has("size_is") || Attrs.has("length_is") || Attrs.has("max_is") ||
        Attrs.has("switch_is") || Attrs.has("iid_is") || Attrs.has("string"))
      return false;
    return true;
  }
};

// Shared table registry for UserMarshal, ContextHandle Rundown, and NDR20
// ExprEval routines.
struct StubAuxTables {
  std::vector<std::string> UserMarshalTypes;
  StringMap<uint16_t> UserMarshalIndex;

  std::vector<std::string> RundownTypes;
  StringMap<uint8_t> RundownIndex;

  struct ExprEvalEntry {
    uint32_t Offset = 0;
    std::string CBaseType;
  };
  std::vector<ExprEvalEntry> ExprEvals;

  uint16_t getOrAddUserMarshal(StringRef LocalName) {
    auto It = UserMarshalIndex.find(LocalName);
    if (It != UserMarshalIndex.end())
      return It->second;
    uint16_t Idx = static_cast<uint16_t>(UserMarshalTypes.size());
    UserMarshalTypes.push_back(LocalName.str());
    UserMarshalIndex[LocalName] = Idx;
    return Idx;
  }

  uint8_t getOrAddRundown(StringRef CtxName) {
    auto It = RundownIndex.find(CtxName);
    if (It != RundownIndex.end())
      return It->second;
    uint8_t Idx = static_cast<uint8_t>(RundownTypes.size());
    RundownTypes.push_back(CtxName.str());
    RundownIndex[CtxName] = Idx;
    return Idx;
  }

  uint16_t addExprEval(uint32_t Offset, StringRef CBaseType) {
    for (size_t I = 0; I < ExprEvals.size(); ++I)
      if (ExprEvals[I].Offset == Offset && ExprEvals[I].CBaseType == CBaseType)
        return static_cast<uint16_t>(I);
    uint16_t Idx = static_cast<uint16_t>(ExprEvals.size());
    ExprEvals.push_back({Offset, CBaseType.str()});
    return Idx;
  }
};

struct CommFaultEntry {
  int16_t CommOff = -2;
  int16_t FaultOff = -2;
};

struct ProcLayout {
  int ExplicitPrimIdx = -1;
  int ExplicitCtxIdx = -1;
  std::string ExplicitCtxName;
  uint8_t ExplicitCtxFlags = 0;

  std::vector<uint32_t> ParamStackOffs;
  uint32_t TotalStackSize = 0;
  uint32_t ReturnStackOff = 0;
  uint16_t FloatArgMask = 0;
  bool HasBigByVal = false;
  bool HasReturn = false;
  CorrScope ParamScope;
  CommFaultEntry CF;
  bool HasCommOrFault = false;
};

static ProcLayout computeProcLayout(const NdrTypeIndex &TI,
                                    const MethodDecl &M,
                                    const InterfaceDecl &Itf, bool IsObject,
                                    uint32_t PtrSize) {
  ProcLayout L;

  // 1. Identify binding handle (explicit handle_t, context handle, implicit,
  //    or auto).
  if (!IsObject) {
    for (size_t I = 0; I < M.Params.size(); ++I) {
      const auto &P = M.Params[I];
      if (P.Type.BaseName == "handle_t" && P.Type.PointerDepth == 0) {
        L.ExplicitPrimIdx = static_cast<int>(I);
        break;
      }
      ResolvedType R = TI.resolve(P.Type);
      if (R.IsContextHandle) {
        L.ExplicitCtxIdx = static_cast<int>(I);
        L.ExplicitCtxName = R.ContextHandleName;
        bool IsIn = P.Attrs.has("in") || !P.Attrs.has("out");
        bool IsOut = P.Attrs.has("out");
        L.ExplicitCtxFlags = (P.Type.PointerDepth > 0 ? 0x80u : 0x00u) |
                             (IsIn ? 0x40u : 0x00u) | (IsOut ? 0x20u : 0x00u);
        break;
      }
    }
  }

  // 2. Compute stack offsets, floating-point register mask (first 8 slots on
  //    x64), and HasBigByVal across ALL parameter slots.
  L.ParamStackOffs.assign(M.Params.size(), 0);
  uint32_t CurStackOff = IsObject ? PtrSize : 0;

  for (size_t I = 0; I < M.Params.size(); ++I) {
    const auto &P = M.Params[I];
    L.ParamStackOffs[I] = CurStackOff;
    ResolvedType R = TI.resolve(P.Type);
    uint32_t SlotIndex = (IsObject ? 1u : 0u) + static_cast<uint32_t>(I);

    if (PtrSize == 8 && SlotIndex < 8 && R.Effective.PointerDepth == 0 &&
        R.Effective.ArrayDims.empty()) {
      if (R.Effective.BaseName == "float" || R.Effective.BaseName == "FLOAT")
        L.FloatArgMask |= static_cast<uint16_t>(1u << (SlotIndex * 2));
      else if (R.Effective.BaseName == "double" ||
               R.Effective.BaseName == "DOUBLE")
        L.FloatArgMask |= static_cast<uint16_t>(2u << (SlotIndex * 2));
    }

    uint32_t ParamStackBytes = PtrSize;
    if (R.Effective.PointerDepth == 0 && R.Effective.ArrayDims.empty() &&
        !R.IsInterfacePtr && !R.IsContextHandle) {
      auto [Sz, Al] = TI.computeSizeAndAlign(P.Type);
      (void)Al;
      if (PtrSize == 8) {
        if (Sz > 8)
          L.HasBigByVal = true;
        ParamStackBytes = 8; // x64 ABI passes >8B structs by hidden ref in 8B slot
      } else {
        ParamStackBytes = static_cast<uint32_t>(alignTo(std::max(Sz, 4u), 4u));
      }
    }

    L.ParamScope.Entries.push_back(
        {P.Name, CurStackOff,
         R.Enum ? static_cast<uint8_t>(FC_ENUM32)
                : mapNdr20BaseType(R.Effective),
         R.Enum ? static_cast<uint8_t>(FC64_INT32)
                : mapNdr64BaseType(R.Effective),
         /*IsField=*/false});
    CurStackOff += ParamStackBytes;
  }

  L.HasReturn =
      !M.ReturnType.BaseName.empty() && M.ReturnType.BaseName != "void";
  L.ReturnStackOff = CurStackOff;
  if (L.HasReturn)
    CurStackOff += PtrSize;
  L.TotalStackSize = CurStackOff;

  // 3. Determine [comm_status] / [fault_status] offsets (method or interface).
  bool MethodHasComm =
      M.Attrs.has("comm_status") || Itf.Attrs.has("comm_status");
  bool MethodHasFault =
      M.Attrs.has("fault_status") || Itf.Attrs.has("fault_status");
  if (MethodHasComm && L.HasReturn)
    L.CF.CommOff = -1;
  if (MethodHasFault && L.HasReturn)
    L.CF.FaultOff = -1;
  for (size_t I = 0; I < M.Params.size(); ++I) {
    if (M.Params[I].Attrs.has("comm_status"))
      L.CF.CommOff = static_cast<int16_t>(L.ParamStackOffs[I]);
    if (M.Params[I].Attrs.has("fault_status"))
      L.CF.FaultOff = static_cast<int16_t>(L.ParamStackOffs[I]);
  }
  L.HasCommOrFault = (L.CF.CommOff != -2 || L.CF.FaultOff != -2);

  return L;
}

//===----------------------------------------------------------------------===//
// Full NDR20 Format String Builder
//===----------------------------------------------------------------------===//

class NdrFormatBuilder {
public:
  const NdrTypeIndex &TI;
  StubAuxTables &Aux;
  uint32_t PtrSize = 8;
  bool Robust = true;

  std::vector<uint8_t> TypeFmt;
  std::vector<uint8_t> ProcFmt;
  StringMap<uint16_t> TypeCache;
  StringSet<> InProgressStructs;
  StringMap<std::vector<size_t>> PendingStructPatches;
  std::string LastPendingStructKey;

  NdrFormatBuilder(const NdrTypeIndex &TI, StubAuxTables &Aux, bool Robust)
      : TI(TI), Aux(Aux), PtrSize(TI.PtrSize), Robust(Robust) {
    // Type format string always begins with 2-byte zero pad (offset 0..1).
    TypeFmt.push_back(0x00);
    TypeFmt.push_back(0x00);
  }

  void pushU16(std::vector<uint8_t> &Buf, uint16_t V) {
    uint8_t B[2];
    support::endian::write16le(B, V);
    Buf.insert(Buf.end(), B, B + 2);
  }
  void pushI16(std::vector<uint8_t> &Buf, int16_t V) {
    pushU16(Buf, static_cast<uint16_t>(V));
  }
  void pushU32(std::vector<uint8_t> &Buf, uint32_t V) {
    uint8_t B[4];
    support::endian::write32le(B, V);
    Buf.insert(Buf.end(), B, B + 4);
  }
  void patchI16(std::vector<uint8_t> &Buf, size_t Pos, int16_t V) {
    support::endian::write16le(Buf.data() + Pos, static_cast<uint16_t>(V));
  }

  void pushRel16To(uint16_t TargetOff, StringRef PendingKey) {
    size_t Pos = TypeFmt.size();
    if (!PendingKey.empty()) {
      pushI16(TypeFmt, 0);
      PendingStructPatches[PendingKey].push_back(Pos);
    } else {
      int16_t Rel = static_cast<int16_t>(static_cast<int32_t>(TargetOff) -
                                         static_cast<int32_t>(Pos));
      pushI16(TypeFmt, Rel);
    }
  }

  void emitCorrelation(StringRef Expr, const CorrScope &Scope,
                       uint16_t RobustFlags = 0x0001u,
                       uint8_t ExtraOp = 0x00u) {
    ParsedCorrExpr Parsed = parseCorrExpr(Expr);
    uint8_t CorrType = 0x40; // Constant fallback
    uint8_t CorrOp = ExtraOp;
    int16_t Offset = 0;

    if (const CorrTarget *Tgt = Scope.find(Parsed.Ident)) {
      uint8_t BaseFC = Tgt->Ndr20BaseFC;
      if (Parsed.IsDeref && ExtraOp == FC_ADD_1) {
        // NDR20 only encodes a single operator byte; combining dereference +
        // add-1 (e.g. [max_is(*pMax)]) uses an FC_CALLBACK ExprEval routine.
        CorrType = Tgt->IsField
                       ? (Scope.FieldIsPointerToArray ? 0x10u : 0x00u)
                       : 0x20u;
        CorrOp = FC_CALLBACK;
        Offset = static_cast<int16_t>(
            Aux.addExprEval(Tgt->Offset, ndr20BaseCType(BaseFC)));
        RobustFlags = 0x0000u;
      } else {
        if (Parsed.IsDeref)
          CorrOp = FC_DEREFERENCE;
        if (Tgt->IsField) {
          CorrType =
              (Scope.FieldIsPointerToArray ? 0x10u : 0x00u) | (BaseFC & 0x0Fu);
          if (Scope.FieldIsPointerToArray)
            Offset = static_cast<int16_t>(Tgt->Offset);
          else
            Offset = static_cast<int16_t>(
                static_cast<int32_t>(Tgt->Offset) -
                static_cast<int32_t>(Scope.CurrentFieldOffset));
        } else {
          CorrType = 0x20u | (BaseFC & 0x0Fu);
          Offset = static_cast<int16_t>(Tgt->Offset);
        }
      }
    } else {
      int64_t ConstVal = 0;
      if (!StringRef(Expr).trim().getAsInteger(0, ConstVal)) {
        CorrType = 0x40;
        Offset = static_cast<int16_t>(ConstVal);
      }
    }

    TypeFmt.push_back(CorrType);
    TypeFmt.push_back(CorrOp);
    pushI16(TypeFmt, Offset);
    if (Robust)
      pushU16(TypeFmt, RobustFlags);
  }

  uint16_t emitConformantString(bool IsWide) {
    std::string Key = IsWide ? "cstr:w" : "cstr:a";
    if (auto It = TypeCache.find(Key); It != TypeCache.end())
      return It->second;
    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    TypeFmt.push_back(IsWide ? FC_C_WSTRING : FC_C_CSTRING);
    TypeFmt.push_back(FC_PAD);
    TypeCache[Key] = Off;
    return Off;
  }

  uint16_t emitSimplePointer(uint8_t PtrFC, uint8_t PtrFlags, uint8_t PointeeFC) {
    std::string Key = "sptr:" + std::to_string(PtrFC) + ":" +
                      std::to_string(PtrFlags) + ":" + std::to_string(PointeeFC);
    if (auto It = TypeCache.find(Key); It != TypeCache.end())
      return It->second;
    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    TypeFmt.push_back(PtrFC);
    TypeFmt.push_back(PtrFlags | 0x08u); // FC_SIMPLE_POINTER
    TypeFmt.push_back(PointeeFC);
    TypeFmt.push_back(FC_PAD);
    TypeCache[Key] = Off;
    return Off;
  }

  uint16_t emitComplexPointer(uint8_t PtrFC, uint8_t PtrFlags,
                              uint16_t PointeeOff,
                              StringRef PendingPointeeKey = "") {
    if (PendingPointeeKey.empty()) {
      std::string Key = "cptr:" + std::to_string(PtrFC) + ":" +
                        std::to_string(PtrFlags) + ":" +
                        std::to_string(PointeeOff);
      if (auto It = TypeCache.find(Key); It != TypeCache.end())
        return It->second;
      uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
      TypeFmt.push_back(PtrFC);
      TypeFmt.push_back(PtrFlags);
      pushRel16To(PointeeOff, "");
      TypeCache[Key] = Off;
      return Off;
    }
    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    TypeFmt.push_back(PtrFC);
    TypeFmt.push_back(PtrFlags);
    pushRel16To(0, PendingPointeeKey);
    return Off;
  }

  uint16_t emitInterfacePtr(const Guid &G, const AttributeList &Attrs,
                            const CorrScope &Scope) {
    if (auto IidExpr = Attrs.getFirstArg("iid_is")) {
      uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
      TypeFmt.push_back(FC_IP);
      TypeFmt.push_back(FC_PAD);
      emitCorrelation(*IidExpr, Scope, /*RobustFlags=*/0x0005u); // early|iid_is
      return Off;
    }
    std::string Key = "ip:" + G.formatCanonical(/*Upper=*/false);
    if (auto It = TypeCache.find(Key); It != TypeCache.end())
      return It->second;
    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    TypeFmt.push_back(FC_IP);
    TypeFmt.push_back(FC_CONSTANT_IID);
    auto Bytes = G.toWindowsBytes();
    TypeFmt.insert(TypeFmt.end(), Bytes.begin(), Bytes.end());
    TypeCache[Key] = Off;
    return Off;
  }

  uint16_t emitContextHandle(StringRef CtxName, uint8_t CtxtFlags,
                             uint8_t Ordinal) {
    uint8_t RundownIdx = Aux.getOrAddRundown(CtxName);
    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    TypeFmt.push_back(FC_BIND_CONTEXT);
    TypeFmt.push_back(CtxtFlags);
    TypeFmt.push_back(RundownIdx);
    TypeFmt.push_back(Ordinal);
    return Off;
  }

  uint16_t emitUserMarshal(StringRef LocalName, const TypeRef &WireType,
                           const TypeRef &LocalRef) {
    std::string Key = "um:" + LocalName.str();
    if (auto It = TypeCache.find(Key); It != TypeCache.end())
      return It->second;

    uint16_t RoutineIdx = Aux.getOrAddUserMarshal(LocalName);
    TypeRef LocalValRef = LocalRef;
    LocalValRef.PointerDepth = 0;
    auto [MemSz, MemAl] = TI.computeSizeAndAlign(LocalValRef);
    uint8_t WireFC = mapNdr20BaseType(WireType);
    uint16_t WirePtrOff = emitSimplePointer(FC_OP, 0x00, WireFC);

    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    uint8_t Flags = 0x80u | static_cast<uint8_t>((std::min(MemAl, 8u) - 1u) & 0x07u);
    TypeFmt.push_back(FC_USER_MARSHAL);
    TypeFmt.push_back(Flags);
    pushU16(TypeFmt, RoutineIdx);
    pushU16(TypeFmt, static_cast<uint16_t>(MemSz));
    pushU16(TypeFmt, 0); // variable wire size
    int16_t Rel = static_cast<int16_t>(static_cast<int32_t>(WirePtrOff) -
                                       static_cast<int32_t>(Off + 8));
    pushI16(TypeFmt, Rel);
    TypeCache[Key] = Off;
    return Off;
  }

  uint16_t emitFixedArray(const TypeRef &ElemType, uint32_t Count,
                          uint8_t DefPtrFC) {
    auto [ElemSz, ElemAl] = TI.computeSizeAndAlign(ElemType);
    uint32_t TotalBytes = ElemSz * Count;
    ResolvedType ElemR = TI.resolve(ElemType);

    uint16_t ElemComplexOff = 0;
    std::string ElemPendingKey;
    bool IsSimpleElem = NdrTypeIndex::isSimpleScalar(ElemR, {});
    if (!IsSimpleElem) {
      CorrScope Empty;
      LastPendingStructKey.clear();
      ElemComplexOff = emitValueType(ElemType, {}, Empty, DefPtrFC);
      ElemPendingKey = std::move(LastPendingStructKey);
      LastPendingStructKey.clear();
    }

    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    if (TotalBytes < 65536u) {
      TypeFmt.push_back(FC_SMFARRAY);
      TypeFmt.push_back(static_cast<uint8_t>((ElemAl > 0 ? ElemAl - 1 : 0) & 0x7u));
      pushU16(TypeFmt, static_cast<uint16_t>(TotalBytes));
    } else {
      TypeFmt.push_back(FC_LGFARRAY);
      TypeFmt.push_back(static_cast<uint8_t>((ElemAl > 0 ? ElemAl - 1 : 0) & 0x7u));
      pushU32(TypeFmt, TotalBytes);
    }

    if (IsSimpleElem) {
      TypeFmt.push_back(ElemR.Enum ? FC_ENUM32 : mapNdr20BaseType(ElemR.Effective));
    } else {
      TypeFmt.push_back(FC_EMBEDDED_COMPLEX);
      TypeFmt.push_back(0x00);
      pushRel16To(ElemComplexOff, ElemPendingKey);
    }
    TypeFmt.push_back(FC_END);
    return Off;
  }

  uint16_t emitConformantArray(const TypeRef &ElemType,
                               const AttributeList &Attrs,
                               const CorrScope &Scope, uint8_t DefPtrFC) {
    auto [ElemSz, ElemAl] = TI.computeSizeAndAlign(ElemType);
    ResolvedType ElemR = TI.resolve(ElemType);
    bool IsSimpleElem = NdrTypeIndex::isSimpleScalar(ElemR, {});
    uint16_t ElemComplexOff = 0;
    std::string ElemPendingKey;
    if (!IsSimpleElem) {
      CorrScope Empty;
      LastPendingStructKey.clear();
      ElemComplexOff = emitValueType(ElemType, {}, Empty, DefPtrFC);
      ElemPendingKey = std::move(LastPendingStructKey);
      LastPendingStructKey.clear();
    }

    auto SizeArg = Attrs.getFirstArg("size_is");
    auto MaxArg = Attrs.getFirstArg("max_is");
    auto LenArg = Attrs.getFirstArg("length_is");
    bool HasLength = LenArg.has_value();
    bool IsMaxIs = !SizeArg.has_value() && MaxArg.has_value();
    std::string SizeExpr =
        SizeArg ? *SizeArg : (MaxArg ? *MaxArg : std::string("1"));

    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    TypeFmt.push_back(HasLength ? FC_CVARRAY : FC_CARRAY);
    TypeFmt.push_back(static_cast<uint8_t>((ElemAl > 0 ? ElemAl - 1 : 0) & 0x7u));
    pushU16(TypeFmt, static_cast<uint16_t>(ElemSz));
    emitCorrelation(SizeExpr, Scope, 0x0001u, IsMaxIs ? FC_ADD_1 : 0x00u);
    if (HasLength)
      emitCorrelation(*LenArg, Scope, 0x0001u);

    if (IsSimpleElem) {
      TypeFmt.push_back(ElemR.Enum ? FC_ENUM32 : mapNdr20BaseType(ElemR.Effective));
    } else {
      TypeFmt.push_back(FC_EMBEDDED_COMPLEX);
      TypeFmt.push_back(0x00);
      pushRel16To(ElemComplexOff, ElemPendingKey);
      TypeFmt.push_back(FC_PAD);
    }
    TypeFmt.push_back(FC_END);
    return Off;
  }

  uint16_t emitUnionArmsTable(const StructDecl &SD, uint8_t DefPtrFC) {
    auto [UnionSz, UnionAl] = TI.computeStructSizeAndAlign(SD);
    (void)UnionAl;

    // Pre-emit any complex arm types before writing the arms table.
    struct ArmInfo {
      bool IsDefault = false;
      int32_t CaseVal = 0;
      bool IsSimple = false;
      uint8_t SimpleFC = FC_LONG;
      uint16_t ComplexOff = 0;
      std::string PendingKey;
    };
    std::vector<ArmInfo> Arms;
    std::optional<ArmInfo> DefaultArm;

    for (size_t I = 0; I < SD.Fields.size(); ++I) {
      const auto &F = SD.Fields[I];
      ArmInfo BaseArm;
      ResolvedType R = TI.resolve(F.Type);
      if (NdrTypeIndex::isSimpleScalar(R, F.Attrs)) {
        BaseArm.IsSimple = true;
        BaseArm.SimpleFC = R.Enum ? FC_ENUM32 : mapNdr20BaseType(R.Effective);
      } else {
        CorrScope Empty;
        LastPendingStructKey.clear();
        BaseArm.ComplexOff = emitValueType(F.Type, F.Attrs, Empty, DefPtrFC);
        BaseArm.PendingKey = std::move(LastPendingStructKey);
        LastPendingStructKey.clear();
      }
      if (F.IsDefaultArm || F.Attrs.has("default")) {
        BaseArm.IsDefault = true;
        DefaultArm = BaseArm;
      } else if (!F.CaseValues.empty()) {
        for (int64_t CV : F.CaseValues) {
          ArmInfo A = BaseArm;
          A.CaseVal = static_cast<int32_t>(CV);
          Arms.push_back(std::move(A));
        }
      } else if (const Attribute *CaseAttr = F.Attrs.find("case");
                 CaseAttr && !CaseAttr->Args.empty()) {
        for (const auto &Arg : CaseAttr->Args) {
          int64_t CV = static_cast<int64_t>(I);
          StringRef(Arg).trim().getAsInteger(0, CV);
          ArmInfo A = BaseArm;
          A.CaseVal = static_cast<int32_t>(CV);
          Arms.push_back(std::move(A));
        }
      } else {
        BaseArm.CaseVal = static_cast<int32_t>(I + 1);
        Arms.push_back(std::move(BaseArm));
      }
    }

    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    pushU16(TypeFmt, static_cast<uint16_t>(UnionSz));
    pushU16(TypeFmt, static_cast<uint16_t>(Arms.size()));
    for (const auto &A : Arms) {
      pushU32(TypeFmt, static_cast<uint32_t>(A.CaseVal));
      if (A.IsSimple) {
        pushU16(TypeFmt, static_cast<uint16_t>(0x8000u | A.SimpleFC));
      } else {
        pushRel16To(A.ComplexOff, A.PendingKey);
      }
    }
    if (!DefaultArm) {
      pushU16(TypeFmt, 0x0000u); // Empty default arm
    } else if (DefaultArm->IsSimple) {
      pushU16(TypeFmt, static_cast<uint16_t>(0x8000u | DefaultArm->SimpleFC));
    } else {
      pushRel16To(DefaultArm->ComplexOff, DefaultArm->PendingKey);
    }
    return Off;
  }

  uint16_t emitUnion(const StructDecl &SD, const AttributeList &Attrs,
                     const CorrScope &Scope, uint8_t DefPtrFC) {
    if (SD.IsEncapsulatedUnion) {
      std::string Key = "eunion:" + SD.effectiveName();
      if (auto It = TypeCache.find(Key); It != TypeCache.end())
        return It->second;
      uint8_t SwFC = mapNdr20BaseType(SD.SwitchType);
      auto [SwSz, SwAl] = TI.computeSizeAndAlign(SD.SwitchType);
      (void)SwAl;
      uint16_t ArmsOff = emitUnionArmsTable(SD, DefPtrFC);
      uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
      TypeFmt.push_back(FC_ENCAPSULATED_UNION);
      TypeFmt.push_back(static_cast<uint8_t>(((SwSz & 0x0Fu) << 4) | (SwFC & 0x0Fu)));
      int16_t Rel = static_cast<int16_t>(static_cast<int32_t>(ArmsOff) -
                                         static_cast<int32_t>(Off + 2));
      pushI16(TypeFmt, Rel);
      TypeCache[Key] = Off;
      return Off;
    }

    // Non-encapsulated union: needs [switch_is] correlation.
    uint8_t SwFC = FC_LONG;
    if (auto SwT = SD.Attrs.getFirstArg("switch_type")) {
      TypeRef SwTR;
      SwTR.BaseName = *SwT;
      SwFC = mapNdr20BaseType(SwTR);
    }
    uint16_t ArmsOff = emitUnionArmsTable(SD, DefPtrFC);
    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    TypeFmt.push_back(FC_NON_ENCAPSULATED_UNION);
    TypeFmt.push_back(SwFC);
    std::string SwExpr = Attrs.getFirstArg("switch_is").value_or("0");
    emitCorrelation(SwExpr, Scope, 0x0001u);
    int16_t Rel = static_cast<int16_t>(static_cast<int32_t>(ArmsOff) -
                                       static_cast<int32_t>(TypeFmt.size()));
    pushI16(TypeFmt, Rel);
    return Off;
  }

  uint16_t emitStruct(const StructDecl &SD, uint8_t DefPtrFC) {
    std::string Key = "struct:" + SD.effectiveName();
    if (auto It = TypeCache.find(Key); It != TypeCache.end())
      return It->second;
    if (InProgressStructs.count(Key)) {
      LastPendingStructKey = Key;
      return 0;
    }
    InProgressStructs.insert(Key);

    auto StructLayout = TI.computeStructSizeAndAlign(SD);
    uint32_t MemSz = StructLayout.first;
    uint32_t MemAl = StructLayout.second;
    auto FieldOffs = TI.computeStructFieldOffsets(SD);
    CorrScope FieldScope = TI.buildStructFieldScope(SD);

    bool HasPointers = false;
    bool NeedsBogus = false;
    for (size_t I = 0; I < SD.Fields.size(); ++I) {
      const auto &F = SD.Fields[I];
      ResolvedType R = TI.resolve(F.Type);
      if (R.Effective.PointerDepth > 0 || R.IsInterfacePtr) {
        HasPointers = true;
        if (PtrSize == 8 || F.Attrs.has("size_is") || F.Attrs.has("length_is") ||
            F.Attrs.has("string") || R.IsInterfacePtr)
          NeedsBogus = true;
      } else if (R.IsUserMarshal || (R.Struct && R.Struct->IsUnion) || R.Enum) {
        NeedsBogus = true;
      }
    }

    // Pre-emit embedded complex non-pointer members and pointer pointees.
    struct FieldDesc {
      bool IsPointer = false;
      bool IsSimple = false;
      uint8_t SimpleFC = FC_LONG;
      uint16_t ComplexOff = 0;
      std::string ComplexPendingKey;
      uint8_t PtrFC = FC_UP;
      bool PtrToSimple = false;
      uint8_t PtrSimpleFC = FC_LONG;
      uint16_t PtrPointeeOff = 0;
      std::string PtrPendingKey;
    };
    std::vector<FieldDesc> FDescs(SD.Fields.size());

    for (size_t I = 0; I < SD.Fields.size(); ++I) {
      const auto &F = SD.Fields[I];
      ResolvedType R = TI.resolve(F.Type);
      FieldScope.CurrentFieldOffset = FieldOffs[I];

      if (R.IsInterfacePtr || F.Attrs.has("iid_is")) {
        FDescs[I].IsPointer = true;
        FDescs[I].PtrFC = NdrTypeIndex::getAttrPtrFC(F.Attrs, DefPtrFC);
        FDescs[I].PtrPointeeOff = emitInterfacePtr(R.InterfaceGuid, F.Attrs, FieldScope);
      } else if (R.Effective.PointerDepth > 0) {
        FDescs[I].IsPointer = true;
        FDescs[I].PtrFC = NdrTypeIndex::getAttrPtrFC(F.Attrs, DefPtrFC);
        if (NdrTypeIndex::hasStringAttr(F.Type, F.Attrs) &&
            R.Effective.PointerDepth == 1) {
          FDescs[I].PtrToSimple = true;
          FDescs[I].PtrSimpleFC =
              isAnsiCharBase(R.Effective.BaseName) ? FC_C_CSTRING : FC_C_WSTRING;
        } else if ((F.Attrs.has("size_is") || F.Attrs.has("max_is") ||
                    F.Attrs.has("length_is")) &&
                   R.Effective.PointerDepth == 1) {
          TypeRef ElemT = R.Effective;
          ElemT.PointerDepth -= 1;
          FieldScope.FieldIsPointerToArray = true;
          FDescs[I].PtrPointeeOff =
              emitConformantArray(ElemT, F.Attrs, FieldScope, DefPtrFC);
          FieldScope.FieldIsPointerToArray = false;
        } else {
          TypeRef Pointee = R.Effective;
          Pointee.PointerDepth -= 1;
          ResolvedType PR = TI.resolve(Pointee);
          if (NdrTypeIndex::isSimpleScalar(PR, {})) {
            FDescs[I].PtrToSimple = true;
            FDescs[I].PtrSimpleFC =
                PR.Enum ? FC_ENUM32 : mapNdr20BaseType(PR.Effective);
          } else {
            LastPendingStructKey.clear();
            FDescs[I].PtrPointeeOff =
                emitValueType(Pointee, {}, FieldScope, DefPtrFC);
            FDescs[I].PtrPendingKey = std::move(LastPendingStructKey);
            LastPendingStructKey.clear();
          }
        }
      } else if (NdrTypeIndex::isSimpleScalar(R, F.Attrs)) {
        FDescs[I].IsSimple = true;
        FDescs[I].SimpleFC =
            R.Enum ? FC_ENUM32 : mapNdr20BaseType(R.Effective);
      } else {
        LastPendingStructKey.clear();
        FDescs[I].ComplexOff =
            emitValueType(F.Type, F.Attrs, FieldScope, DefPtrFC);
        FDescs[I].ComplexPendingKey = std::move(LastPendingStructKey);
        LastPendingStructKey.clear();
      }
    }

    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    uint8_t AlignM1 = static_cast<uint8_t>((MemAl > 0 ? MemAl - 1 : 0) & 0x7u);

    auto emitPadBytes = [&](uint32_t Pad) {
      while (Pad > 0) {
        uint32_t Chunk = std::min<uint32_t>(Pad, 7u);
        TypeFmt.push_back(static_cast<uint8_t>(FC_STRUCTPAD1 + (Chunk - 1)));
        Pad -= Chunk;
      }
    };

    auto emitMemberBody = [&](uint8_t PtrMemberFC) {
      uint32_t Cur = 0;
      for (size_t I = 0; I < SD.Fields.size(); ++I) {
        if (FieldOffs[I] > Cur)
          emitPadBytes(FieldOffs[I] - Cur);
        if (FDescs[I].IsPointer) {
          TypeFmt.push_back(PtrMemberFC);
        } else if (FDescs[I].IsSimple) {
          TypeFmt.push_back(FDescs[I].SimpleFC);
        } else {
          TypeFmt.push_back(FC_EMBEDDED_COMPLEX);
          TypeFmt.push_back(0x00);
          pushRel16To(FDescs[I].ComplexOff, FDescs[I].ComplexPendingKey);
        }
        auto [FSz, FAl] = TI.computeSizeAndAlign(SD.Fields[I].Type);
        (void)FAl;
        Cur = FieldOffs[I] + FSz;
      }
      if (MemSz > Cur)
        emitPadBytes(MemSz - Cur);
      TypeFmt.push_back(FC_END);
    };

    auto emitPtrDesc = [&](const FieldDesc &FD) {
      if (FD.PtrToSimple) {
        TypeFmt.push_back(FD.PtrFC);
        TypeFmt.push_back(0x08);
        TypeFmt.push_back(FD.PtrSimpleFC);
        TypeFmt.push_back(FC_PAD);
      } else {
        TypeFmt.push_back(FD.PtrFC);
        TypeFmt.push_back(0x00);
        pushRel16To(FD.PtrPointeeOff, FD.PtrPendingKey);
      }
    };

    if (!HasPointers && !NeedsBogus) {
      TypeFmt.push_back(FC_STRUCT);
      TypeFmt.push_back(AlignM1);
      pushU16(TypeFmt, static_cast<uint16_t>(MemSz));
      emitMemberBody(FC_LONG);
    } else if (HasPointers && !NeedsBogus && PtrSize == 4) {
      // 32-bit FC_PSTRUCT with inline FC_PP pointer layout.
      TypeFmt.push_back(FC_PSTRUCT);
      TypeFmt.push_back(AlignM1);
      pushU16(TypeFmt, static_cast<uint16_t>(MemSz));
      TypeFmt.push_back(FC_PP);
      TypeFmt.push_back(FC_PAD);
      for (size_t I = 0; I < SD.Fields.size(); ++I) {
        if (!FDescs[I].IsPointer)
          continue;
        TypeFmt.push_back(FC_NO_REPEAT);
        TypeFmt.push_back(FC_PAD);
        pushU16(TypeFmt, static_cast<uint16_t>(FieldOffs[I]));
        pushU16(TypeFmt, static_cast<uint16_t>(FieldOffs[I]));
        emitPtrDesc(FDescs[I]);
      }
      TypeFmt.push_back(FC_END);
      emitMemberBody(FC_LONG);
    } else {
      // FC_BOGUS_STRUCT (64-bit pointer structs & complex structs).
      TypeFmt.push_back(FC_BOGUS_STRUCT);
      TypeFmt.push_back(AlignM1);
      pushU16(TypeFmt, static_cast<uint16_t>(MemSz));
      pushI16(TypeFmt, 0); // conf array offset (none)
      size_t PtrLayoutOffPos = TypeFmt.size();
      pushI16(TypeFmt, 0); // patched if HasPointers

      emitMemberBody(FC_POINTER);
      if (TypeFmt.size() % 2 != 0)
        TypeFmt.push_back(FC_PAD);

      if (HasPointers) {
        int16_t PtrRel = static_cast<int16_t>(
            static_cast<int32_t>(TypeFmt.size()) -
            static_cast<int32_t>(PtrLayoutOffPos));
        patchI16(TypeFmt, PtrLayoutOffPos, PtrRel);
        for (size_t I = 0; I < SD.Fields.size(); ++I)
          if (FDescs[I].IsPointer)
            emitPtrDesc(FDescs[I]);
      }
    }

    InProgressStructs.erase(Key);
    TypeCache[Key] = Off;
    if (auto PIt = PendingStructPatches.find(Key);
        PIt != PendingStructPatches.end()) {
      for (size_t PatchPos : PIt->second) {
        int16_t Rel = static_cast<int16_t>(static_cast<int32_t>(Off) -
                                           static_cast<int32_t>(PatchPos));
        patchI16(TypeFmt, PatchPos, Rel);
      }
      PendingStructPatches.erase(PIt);
    }
    return Off;
  }

  uint16_t emitValueType(const TypeRef &Raw, const AttributeList &Attrs,
                         const CorrScope &Scope, uint8_t DefPtrFC) {
    ResolvedType R = TI.resolve(Raw);

    if (!R.Effective.ArrayDims.empty()) {
      uint32_t Count = TI.parseArrayElementCount(R.Effective);
      TypeRef Elem = R.Effective;
      Elem.IsArray = false;
      Elem.ArrayDims.clear();
      Elem.ArraySizeExpr.clear();
      if (Count > 0)
        return emitFixedArray(Elem, Count, DefPtrFC);
    }

    if (R.IsUserMarshal && R.Effective.PointerDepth == 0)
      return emitUserMarshal(R.UserMarshalLocalName, R.UserMarshalWireType,
                             Raw);

    if ((R.IsInterfacePtr || Attrs.has("iid_is")) &&
        R.Effective.PointerDepth <= 1)
      return emitInterfacePtr(R.InterfaceGuid, Attrs, Scope);

    if (R.Effective.PointerDepth > 0) {
      uint8_t PtrFC = NdrTypeIndex::getAttrPtrFC(Attrs, DefPtrFC);
      if (NdrTypeIndex::hasStringAttr(Raw, Attrs) &&
          R.Effective.PointerDepth == 1) {
        return emitSimplePointer(
            PtrFC, 0x00,
            isAnsiCharBase(R.Effective.BaseName) ? FC_C_CSTRING : FC_C_WSTRING);
      }
      if ((Attrs.has("size_is") || Attrs.has("max_is") ||
           Attrs.has("length_is")) &&
          R.Effective.PointerDepth == 1) {
        TypeRef Elem = R.Effective;
        Elem.PointerDepth -= 1;
        uint16_t ArrOff = emitConformantArray(Elem, Attrs, Scope, DefPtrFC);
        return emitComplexPointer(PtrFC, 0x00, ArrOff);
      }
      TypeRef Pointee = R.Effective;
      Pointee.PointerDepth -= 1;
      ResolvedType PR = TI.resolve(Pointee);
      if (PR.Effective.PointerDepth > 0 || PR.IsInterfacePtr ||
          Attrs.has("iid_is")) {
        LastPendingStructKey.clear();
        uint16_t InnerOff = emitValueType(Pointee, Attrs, Scope, DefPtrFC);
        std::string Pending = std::move(LastPendingStructKey);
        LastPendingStructKey.clear();
        return emitComplexPointer(PtrFC, 0x10 /*FC_POINTER_DEREF*/, InnerOff,
                                  Pending);
      }
      if (NdrTypeIndex::isSimpleScalar(PR, {})) {
        return emitSimplePointer(
            PtrFC, 0x00, PR.Enum ? FC_ENUM32 : mapNdr20BaseType(PR.Effective));
      }
      LastPendingStructKey.clear();
      uint16_t InnerOff = emitValueType(Pointee, Attrs, Scope, DefPtrFC);
      std::string Pending = std::move(LastPendingStructKey);
      LastPendingStructKey.clear();
      return emitComplexPointer(PtrFC, 0x00, InnerOff, Pending);
    }

    if (R.Struct) {
      if (R.Struct->IsUnion)
        return emitUnion(*R.Struct, Attrs, Scope, DefPtrFC);
      return emitStruct(*R.Struct, DefPtrFC);
    }

    // Fallback scalar wrapper
    return emitSimplePointer(FC_RP, 0x0C,
                             R.Enum ? FC_ENUM32 : mapNdr20BaseType(R.Effective));
  }

  /// Append an Oicf/Oi2 procedure descriptor and return its starting offset.
  uint16_t addProc(uint16_t ProcNum, const MethodDecl &M,
                   const InterfaceDecl &Itf, bool IsObject,
                   CommFaultEntry *OutCF = nullptr) {
    uint16_t StartOff = static_cast<uint16_t>(ProcFmt.size());
    uint8_t DefPtrFC = NdrTypeIndex::getDefaultPtrFC(Itf);
    ProcLayout Layout = computeProcLayout(TI, M, Itf, IsObject, PtrSize);
    if (OutCF)
      *OutCF = Layout.CF;

    // 1. Build parameter descriptor payloads (emitting complex type strings).
    struct BuiltParam {
      uint16_t Flags = 0;
      uint16_t StackOff = 0;
      bool IsBaseType = false;
      uint8_t BaseFC = 0;
      uint16_t TypeOff = 0;
    };
    std::vector<BuiltParam> BuiltParams;
    bool ClientMustSize = false;
    bool ServerMustSize = false;
    bool HasCltCorr = false;
    bool HasSrvCorr = false;
    bool UsesFullPtr = false;
    uint8_t NextCtxOrdinal = 0;
    uint8_t ExplicitCtxOrdinal = 0;

    for (size_t I = 0; I < M.Params.size(); ++I) {
      if (static_cast<int>(I) == Layout.ExplicitPrimIdx)
        continue;
      const auto &P = M.Params[I];
      ResolvedType R = TI.resolve(P.Type);

      bool IsIn = P.Attrs.has("in") || !P.Attrs.has("out");
      bool IsOut = P.Attrs.has("out");
      bool HasCorr = P.Attrs.has("size_is") || P.Attrs.has("length_is") ||
                     P.Attrs.has("max_is") || P.Attrs.has("switch_is") ||
                     P.Attrs.has("iid_is");
      if (HasCorr) {
        if (IsIn)
          HasSrvCorr = true;
        if (IsOut)
          HasCltCorr = true;
      }
      if (P.Attrs.has("ptr"))
        UsesFullPtr = true;

      BuiltParam BP;
      BP.StackOff = static_cast<uint16_t>(Layout.ParamStackOffs[I]);
      if (IsIn)
        BP.Flags |= 0x0008u; // IsIn
      if (IsOut)
        BP.Flags |= 0x0010u; // IsOut

      // Context handle parameter
      if (R.IsContextHandle) {
        uint8_t Ord = NextCtxOrdinal++;
        if (static_cast<int>(I) == Layout.ExplicitCtxIdx)
          ExplicitCtxOrdinal = Ord;
        bool ViaPtr = R.Effective.PointerDepth > 0;
        uint8_t CFlags = (ViaPtr ? 0x80u : 0x00u) | (IsIn ? 0x40u : 0x00u) |
                         (IsOut ? 0x20u : 0x00u) |
                         (IsIn ? 0x01u : 0x00u); // can't be null if [in]
        uint16_t CtxOff = emitContextHandle(R.ContextHandleName, CFlags, Ord);
        if (ViaPtr)
          BP.Flags |= 0x0100u; // IsSimpleRef
        BP.TypeOff = CtxOff;
        BuiltParams.push_back(BP);
        continue;
      }

      // User marshal parameter (by value or by pointer)
      if (R.IsUserMarshal) {
        if (IsIn)
          ClientMustSize = true;
        if (IsOut)
          ServerMustSize = true;
        BP.Flags |= 0x0003u; // MustSize | MustFree
        uint16_t UMOff = emitUserMarshal(R.UserMarshalLocalName,
                                         R.UserMarshalWireType, P.Type);
        if (R.Effective.PointerDepth == 0) {
          BP.Flags |= 0x0080u; // IsByValue
          BP.TypeOff = UMOff;
        } else if (R.Effective.PointerDepth == 1) {
          BP.Flags |= 0x0100u; // IsSimpleRef
          BP.TypeOff = UMOff;
        } else {
          uint16_t PtrOff = emitComplexPointer(
              NdrTypeIndex::getAttrPtrFC(P.Attrs, FC_RP), 0x10, UMOff);
          BP.TypeOff = PtrOff;
        }
        BuiltParams.push_back(BP);
        continue;
      }

      // Simple scalar by value
      if (NdrTypeIndex::isSimpleScalar(R, P.Attrs)) {
        BP.Flags |= 0x0040u; // IsBasetype
        BP.IsBaseType = true;
        BP.BaseFC = R.Enum ? FC_ENUM32 : mapNdr20BaseType(R.Effective);
        BuiltParams.push_back(BP);
        continue;
      }

      // Simple ref pointer to scalar (e.g. [out] long *pVal)
      if (R.Effective.PointerDepth == 1 && !NdrTypeIndex::hasStringAttr(P.Type, P.Attrs) &&
          !HasCorr && !R.IsInterfacePtr) {
        TypeRef Pointee = R.Effective;
        Pointee.PointerDepth = 0;
        ResolvedType PR = TI.resolve(Pointee);
        uint8_t PtrFC = NdrTypeIndex::getAttrPtrFC(P.Attrs, FC_RP);
        if (PtrFC == FC_RP && NdrTypeIndex::isSimpleScalar(PR, {})) {
          BP.Flags |= 0x0140u; // IsSimpleRef | IsBasetype
          if (IsOut && !IsIn)
            BP.Flags |= 0x2000u; // srv alloc size = 8
          BP.IsBaseType = true;
          BP.BaseFC = PR.Enum ? FC_ENUM32 : mapNdr20BaseType(PR.Effective);
          BuiltParams.push_back(BP);
          continue;
        }
      }

      // Complex parameter (strings, arrays, structs, unions, interface ptrs,
      // multi-level pointers)
      if (IsIn)
        ClientMustSize = true;
      if (IsOut)
        ServerMustSize = true;
      BP.Flags |= 0x0003u; // MustSize | MustFree

      if (R.IsInterfacePtr || P.Attrs.has("iid_is")) {
        uint16_t IPOff =
            emitInterfacePtr(R.InterfaceGuid, P.Attrs, Layout.ParamScope);
        if (R.Effective.PointerDepth <= 1) {
          BP.TypeOff = IPOff;
        } else {
          // e.g. [out] IFoo **ppObj -> FC_RP [pointer_deref] -> FC_IP
          uint8_t PtrFC = NdrTypeIndex::getAttrPtrFC(P.Attrs, FC_RP);
          uint16_t OuterOff = emitComplexPointer(PtrFC, 0x10, IPOff);
          BP.TypeOff = OuterOff;
        }
      } else if (R.Effective.PointerDepth == 1 &&
                 NdrTypeIndex::getAttrPtrFC(P.Attrs, FC_RP) == FC_RP) {
        // Simple ref pointer: IsSimpleRef points directly at pointee!
        BP.Flags |= 0x0100u; // IsSimpleRef
        if (NdrTypeIndex::hasStringAttr(P.Type, P.Attrs)) {
          BP.TypeOff = emitConformantString(!isAnsiCharBase(R.Effective.BaseName));
        } else if (P.Attrs.has("size_is") || P.Attrs.has("max_is") ||
                   P.Attrs.has("length_is")) {
          TypeRef Elem = R.Effective;
          Elem.PointerDepth = 0;
          BP.TypeOff =
              emitConformantArray(Elem, P.Attrs, Layout.ParamScope, DefPtrFC);
        } else {
          TypeRef Pointee = R.Effective;
          Pointee.PointerDepth = 0;
          BP.TypeOff =
              emitValueType(Pointee, P.Attrs, Layout.ParamScope, DefPtrFC);
        }
      } else if (R.Effective.PointerDepth == 0) {
        BP.Flags |= 0x0080u; // IsByValue
        BP.TypeOff = emitValueType(P.Type, P.Attrs, Layout.ParamScope, DefPtrFC);
      } else {
        BP.TypeOff = emitValueType(P.Type, P.Attrs, Layout.ParamScope, DefPtrFC);
      }
      BuiltParams.push_back(BP);
    }

    // Build optional return value descriptor before emitting Oi2 header flags.
    std::optional<BuiltParam> RetBP;
    if (Layout.HasReturn) {
      BuiltParam RBP;
      RBP.StackOff = static_cast<uint16_t>(Layout.ReturnStackOff);
      RBP.Flags = 0x0030u; // IsOut | IsReturn
      ResolvedType RetR = TI.resolve(M.ReturnType);
      bool IsScalarRet = NdrTypeIndex::isSimpleScalar(RetR, {});
      bool IsErr = M.ReturnType.BaseName == "error_status_t" ||
                   (Layout.HasCommOrFault && IsScalarRet);
      if (IsErr || IsScalarRet) {
        RBP.Flags |= 0x0040u; // IsBasetype
        RBP.IsBaseType = true;
        RBP.BaseFC = IsErr
                         ? FC_ERROR_STATUS_T
                         : (RetR.Enum ? FC_ENUM32
                                      : mapNdr20BaseType(RetR.Effective));
      } else if (RetR.IsContextHandle) {
        RBP.TypeOff = emitContextHandle(RetR.ContextHandleName, 0x20u /*IsOut*/,
                                        NextCtxOrdinal++);
      } else {
        ServerMustSize = true;
        RBP.Flags |= 0x0003u; // MustSize | MustFree
        if (RetR.IsUserMarshal && RetR.Effective.PointerDepth == 0) {
          RBP.Flags |= 0x0080u; // IsByValue
          RBP.TypeOff = emitUserMarshal(RetR.UserMarshalLocalName,
                                        RetR.UserMarshalWireType, M.ReturnType);
        } else {
          if (RetR.Effective.PointerDepth == 0 && !RetR.IsInterfacePtr)
            RBP.Flags |= 0x0080u; // IsByValue
          RBP.TypeOff =
              emitValueType(M.ReturnType, {}, Layout.ParamScope, DefPtrFC);
        }
      }
      RetBP = RBP;
    }

    // 2. Emit Oi/Oi2 procedure header!
    uint8_t HandleType = FC_AUTO_HANDLE;
    if (!IsObject) {
      if (Layout.ExplicitPrimIdx >= 0 || Layout.ExplicitCtxIdx >= 0)
        HandleType = 0x00;
      else if (Itf.HandleKind == RpcHandleKind::Implicit)
        HandleType = FC_BIND_PRIMITIVE;
      else
        HandleType = FC_AUTO_HANDLE;
    }

    uint8_t OldFlags = IsObject ? (UsesFullPtr ? 0x6Du : 0x6Cu)
                                : (Layout.HasCommOrFault ? 0x68u : 0x48u);

    uint8_t ParamCount =
        static_cast<uint8_t>(BuiltParams.size() + (RetBP ? 1 : 0));

    ProcFmt.push_back(HandleType);
    ProcFmt.push_back(OldFlags);
    pushU32(ProcFmt, 0); // RpcFlags
    pushU16(ProcFmt, ProcNum);
    pushU16(ProcFmt, static_cast<uint16_t>(Layout.TotalStackSize));

    // Explicit handle descriptor
    if (!IsObject && Layout.ExplicitPrimIdx >= 0) {
      ProcFmt.push_back(FC_BIND_PRIMITIVE);
      ProcFmt.push_back(0x00);
      pushU16(ProcFmt,
              static_cast<uint16_t>(Layout.ParamStackOffs[Layout.ExplicitPrimIdx]));
    } else if (!IsObject && Layout.ExplicitCtxIdx >= 0) {
      uint8_t RundownIdx = Aux.getOrAddRundown(Layout.ExplicitCtxName);
      ProcFmt.push_back(FC_BIND_CONTEXT);
      ProcFmt.push_back(Layout.ExplicitCtxFlags);
      pushU16(ProcFmt,
              static_cast<uint16_t>(Layout.ParamStackOffs[Layout.ExplicitCtxIdx]));
      ProcFmt.push_back(RundownIdx);
      ProcFmt.push_back(ExplicitCtxOrdinal);
    }

    // Client / Server constant buffer size hints
    pushU16(ProcFmt, ClientMustSize ? 0 : static_cast<uint16_t>(8 * (M.Params.size() + 1)));
    pushU16(ProcFmt, ServerMustSize ? 0 : 8);

    // Oi2 flags
    uint8_t Oi2Flags = (ServerMustSize ? 0x01u : 0x00u) |
                       (ClientMustSize ? 0x02u : 0x00u) |
                       (Layout.HasReturn ? 0x04u : 0x00u) |
                       (Robust ? 0x40u : 0x00u);
    ProcFmt.push_back(Oi2Flags);
    ProcFmt.push_back(ParamCount);

    // /robust extension header (10B on 64-bit, 8B on 32-bit)
    if (Robust) {
      uint8_t ExtSize = (PtrSize == 8) ? 10 : 8;
      uint8_t ExtFlags = 0x01u | // new corr desc
                         (HasCltCorr ? 0x02u : 0x00u) |
                         (HasSrvCorr ? 0x04u : 0x00u) |
                         (Layout.HasBigByVal ? 0x80u : 0x00u);
      ProcFmt.push_back(ExtSize);
      ProcFmt.push_back(ExtFlags);
      pushU16(ProcFmt, HasCltCorr ? 1 : 0);
      pushU16(ProcFmt, HasSrvCorr ? 1 : 0);
      pushU16(ProcFmt, 0); // notify index
      if (PtrSize == 8)
        pushU16(ProcFmt, Layout.FloatArgMask);
    }

    // Parameter descriptors (6 bytes each)
    auto emitParamDesc = [&](const BuiltParam &BP) {
      pushU16(ProcFmt, BP.Flags);
      pushU16(ProcFmt, BP.StackOff);
      if (BP.IsBaseType) {
        ProcFmt.push_back(BP.BaseFC);
        ProcFmt.push_back(0x00);
      } else {
        pushU16(ProcFmt, BP.TypeOff);
      }
    };
    for (const auto &BP : BuiltParams)
      emitParamDesc(BP);
    if (RetBP)
      emitParamDesc(*RetBP);

    return StartOff;
  }

  void finalize() {
    TypeFmt.push_back(0x00);
    ProcFmt.push_back(0x00);
  }
};

//===----------------------------------------------------------------------===//
// Full NDR64 Typed Fragment Builder (64-bit targets with /protocol all|ndr64)
//===----------------------------------------------------------------------===//

class Ndr64FormatBuilder {
public:
  const NdrTypeIndex &TI;
  StubAuxTables &Aux;

  struct Fragment {
    uint32_t Id = 0;
    std::string TypedefDecl;
    std::string DefBody;
  };
  std::vector<Fragment> Frags;
  StringMap<uint32_t> Cache;
  uint32_t NextId = 1;

  Ndr64FormatBuilder(const NdrTypeIndex &TI, StubAuxTables &Aux)
      : TI(TI), Aux(Aux) {}

  uint32_t reserveFragmentId() {
    uint32_t Id = NextId++;
    Frags.push_back({Id, "", ""});
    return Id;
  }

  void fillFragment(uint32_t Id, std::string TypeDecl, std::string Body) {
    Frags[Id - 1].TypedefDecl = std::move(TypeDecl);
    Frags[Id - 1].DefBody = std::move(Body);
  }

  uint32_t addFragment(std::string TypeDecl, std::string Body) {
    uint32_t Id = reserveFragmentId();
    fillFragment(Id, std::move(TypeDecl), std::move(Body));
    return Id;
  }

  static std::string fragRef(uint32_t Id) {
    return "&__midl_frag" + std::to_string(Id);
  }

  static std::string fmtHexByte(uint8_t B) {
    return formatv("0x{0:x-2}", static_cast<unsigned>(B)).str();
  }

  uint32_t getBaseTypeFrag(uint8_t FC64) {
    std::string Key = "b:" + std::to_string(FC64);
    if (auto It = Cache.find(Key); It != Cache.end())
      return It->second;
    std::string Body = fmtHexByte(FC64);
    uint32_t Id = addFragment("NDR64_FORMAT_CHAR", Body);
    Cache[Key] = Id;
    return Id;
  }

  uint32_t getConformantStringFrag(bool IsWide) {
    std::string Key = IsWide ? "str:w" : "str:a";
    if (auto It = Cache.find(Key); It != Cache.end())
      return It->second;
    std::string Body;
    raw_string_ostream OS(Body);
    OS << "{\n    {\n";
    OS << "        "
       << fmtHexByte(IsWide ? FC64_CONF_WCHAR_STRING : FC64_CONF_CHAR_STRING)
       << ",\n";
    OS << "        { 0, 0, 0, 0, 0, 0, 0, 0 },\n";
    OS << "        (NDR64_UINT16) " << (IsWide ? 2 : 1) << "\n";
    OS << "    }\n}";
    uint32_t Id = addFragment("struct _NDR64_CONFORMANT_STRING_FORMAT", Body);
    Cache[Key] = Id;
    return Id;
  }

  uint32_t getPointerFrag(uint8_t PtrFC64, uint8_t Flags, uint32_t PointeeId) {
    std::string Key = "p:" + std::to_string(PtrFC64) + ":" +
                      std::to_string(Flags) + ":" + std::to_string(PointeeId);
    if (auto It = Cache.find(Key); It != Cache.end())
      return It->second;
    std::string Body;
    raw_string_ostream OS(Body);
    OS << "{\n";
    OS << "    " << fmtHexByte(PtrFC64) << ",\n";
    OS << "    (NDR64_UINT8) " << static_cast<unsigned>(Flags) << ",\n";
    OS << "    (NDR64_UINT16) 0,\n";
    OS << "    " << fragRef(PointeeId) << "\n";
    OS << "}";
    uint32_t Id = addFragment("struct _NDR64_POINTER_FORMAT", Body);
    Cache[Key] = Id;
    return Id;
  }

  uint32_t getCorrExprFrag(StringRef Expr, const CorrScope &Scope,
                           uint32_t HeaderFlags = 0x00000001u,
                           bool AddOne = false) {
    ParsedCorrExpr Parsed = parseCorrExpr(Expr);
    const CorrTarget *Tgt = Scope.find(Parsed.Ident);

    if (!Tgt) {
      int64_t ConstVal = 0;
      StringRef(Expr).trim().getAsInteger(0, ConstVal);
      if (AddOne)
        ConstVal += 1;
      std::string TD = "struct {\n    NDR64_FORMAT_UINT32 frag1;\n"
                       "    struct _NDR64_EXPR_CONST32 frag2;\n}";
      std::string Body;
      raw_string_ostream OS(Body);
      OS << "{\n";
      OS << "    (NDR64_UINT32) " << HeaderFlags << ",\n";
      OS << "    { 1, 0, 0, (NDR64_UINT32) "
         << static_cast<uint32_t>(ConstVal) << " }\n";
      OS << "}";
      return addFragment(TD, Body);
    }

    if (AddOne && Parsed.IsDeref) {
      // (*var) + 1: OP_PLUS (0x0e), OP_UNARY_INDIRECTION (0x05), EXPR_VAR,
      // EXPR_NOOP (4B alignment pad before CONST64), EXPR_CONST64 (1).
      std::string TD = "struct {\n    NDR64_FORMAT_UINT32 frag1;\n"
                       "    struct _NDR64_EXPR_OPERATOR frag2;\n"
                       "    struct _NDR64_EXPR_OPERATOR frag3;\n"
                       "    struct _NDR64_EXPR_VAR frag4;\n"
                       "    struct _NDR64_EXPR_NOOP frag5;\n"
                       "    struct _NDR64_EXPR_CONST64 frag6;\n}";
      std::string Body;
      raw_string_ostream OS(Body);
      OS << "{\n";
      OS << "    (NDR64_UINT32) " << HeaderFlags << ",\n";
      OS << "    { 4, 0x0e, 0, 0 },\n"; // FC_EXPR_OPER, OP_PLUS
      OS << "    { 4, 0x05, " << fmtHexByte(Tgt->Ndr64BaseFC)
         << ", 0 },\n"; // FC_EXPR_OPER, OP_UNARY_INDIRECTION
      OS << "    { 3, " << fmtHexByte(FC64_UINT64)
         << ", 0, (NDR64_UINT32) " << Tgt->Offset << " },\n";
      OS << "    { 5, 4, 0 },\n"; // FC_EXPR_NOOP (4B pad)
      OS << "    { 2, " << fmtHexByte(FC64_INT64)
         << ", 0, (NDR64_INT64) 1 }\n";
      OS << "}";
      return addFragment(TD, Body);
    }

    if (AddOne) {
      // var + 1: OP_PLUS (0x0e), EXPR_VAR, EXPR_CONST64 (1).
      std::string TD = "struct {\n    NDR64_FORMAT_UINT32 frag1;\n"
                       "    struct _NDR64_EXPR_OPERATOR frag2;\n"
                       "    struct _NDR64_EXPR_VAR frag3;\n"
                       "    struct _NDR64_EXPR_CONST64 frag4;\n}";
      std::string Body;
      raw_string_ostream OS(Body);
      OS << "{\n";
      OS << "    (NDR64_UINT32) " << HeaderFlags << ",\n";
      OS << "    { 4, 0x0e, 0, 0 },\n"; // FC_EXPR_OPER, OP_PLUS
      OS << "    { 3, " << fmtHexByte(Tgt->Ndr64BaseFC)
         << ", 0, (NDR64_UINT32) " << Tgt->Offset << " },\n";
      OS << "    { 2, " << fmtHexByte(FC64_INT64)
         << ", 0, (NDR64_INT64) 1 }\n";
      OS << "}";
      return addFragment(TD, Body);
    }

    if (Parsed.IsDeref) {
      std::string TD = "struct {\n    NDR64_FORMAT_UINT32 frag1;\n"
                       "    struct _NDR64_EXPR_OPERATOR frag2;\n"
                       "    struct _NDR64_EXPR_VAR frag3;\n}";
      std::string Body;
      raw_string_ostream OS(Body);
      OS << "{\n";
      OS << "    (NDR64_UINT32) " << HeaderFlags << ",\n";
      OS << "    { 4, 0x05, " << fmtHexByte(Tgt->Ndr64BaseFC)
         << ", 0 },\n"; // FC_EXPR_OPER, OP_UNARY_INDIRECTION
      OS << "    { 3, " << fmtHexByte(FC64_UINT64)
         << ", 0, (NDR64_UINT32) " << Tgt->Offset << " }\n";
      OS << "}";
      return addFragment(TD, Body);
    }

    std::string TD = "struct {\n    NDR64_FORMAT_UINT32 frag1;\n"
                     "    struct _NDR64_EXPR_VAR frag2;\n}";
    std::string Body;
    raw_string_ostream OS(Body);
    OS << "{\n";
    OS << "    (NDR64_UINT32) " << HeaderFlags << ",\n";
    OS << "    { 3, " << fmtHexByte(Tgt->Ndr64BaseFC)
       << ", 0, (NDR64_UINT32) " << Tgt->Offset << " }\n";
    OS << "}";
    return addFragment(TD, Body);
  }

  uint32_t getInterfacePtrFrag(const Guid &G, const AttributeList &Attrs,
                               const CorrScope &Scope) {
    if (auto IidExpr = Attrs.getFirstArg("iid_is")) {
      uint32_t CorrId = getCorrExprFrag(*IidExpr, Scope, 0x00000001u);
      std::string Body;
      raw_string_ostream OS(Body);
      OS << "{\n";
      OS << "    0x24,\n"; // FC64_IP
      OS << "    (NDR64_UINT8) 0,\n";
      OS << "    (NDR64_UINT16) 0,\n";
      OS << "    " << fragRef(CorrId) << "\n";
      OS << "}";
      return addFragment("struct _NDR64_IID_FORMAT", Body);
    }
    std::string Key = "ip:" + G.formatCanonical(/*Upper=*/false);
    if (auto It = Cache.find(Key); It != Cache.end())
      return It->second;
    std::string Body;
    raw_string_ostream OS(Body);
    OS << "{\n";
    OS << "    0x24,\n"; // FC64_IP
    OS << "    (NDR64_UINT8) 1,\n"; // ConstantIID
    OS << "    (NDR64_UINT16) 0,\n";
    OS << "    " << G.formatCInit(/*Upper=*/false, /*Spaces=*/false) << "\n";
    OS << "}";
    uint32_t Id = addFragment("struct _NDR64_CONSTANT_IID_FORMAT", Body);
    Cache[Key] = Id;
    return Id;
  }

  uint32_t getContextHandleFrag(StringRef CtxName, uint8_t CtxtFlags,
                                uint8_t Ordinal) {
    uint8_t RundownIdx = Aux.getOrAddRundown(CtxName);
    std::string Body;
    raw_string_ostream OS(Body);
    OS << "{\n";
    OS << "    0x70,\n"; // FC64_BIND_CONTEXT
    OS << "    (NDR64_UINT8) " << static_cast<unsigned>(CtxtFlags) << ",\n";
    OS << "    (NDR64_UINT8) " << static_cast<unsigned>(RundownIdx) << ",\n";
    OS << "    (NDR64_UINT8) " << static_cast<unsigned>(Ordinal) << "\n";
    OS << "}";
    return addFragment("struct _NDR64_CONTEXT_HANDLE_FORMAT", Body);
  }

  uint32_t getUserMarshalFrag(StringRef LocalName, const TypeRef &WireType,
                              const TypeRef &LocalRef) {
    std::string Key = "um:" + LocalName.str();
    if (auto It = Cache.find(Key); It != Cache.end())
      return It->second;
    uint16_t RoutineIdx = Aux.getOrAddUserMarshal(LocalName);
    TypeRef LocalValRef = LocalRef;
    LocalValRef.PointerDepth = 0;
    auto [MemSz, MemAl] = TI.computeSizeAndAlign(LocalValRef);
    uint32_t WireBase = getBaseTypeFrag(mapNdr64BaseType(WireType));
    uint32_t WirePtr = getPointerFrag(FC64_OP, 0, WireBase);

    std::string Body;
    raw_string_ostream OS(Body);
    OS << "{\n";
    OS << "    0xa2,\n"; // FC64_USER_MARSHAL
    OS << "    (NDR64_UINT8) 128,\n"; // UniquePointer
    OS << "    (NDR64_UINT16) " << RoutineIdx << ",\n";
    OS << "    (NDR64_UINT16) 7,\n"; // wire align
    OS << "    (NDR64_UINT16) " << (MemAl > 0 ? MemAl - 1 : 0) << ",\n";
    OS << "    (NDR64_UINT32) " << MemSz << ",\n";
    OS << "    (NDR64_UINT32) 0,\n";
    OS << "    " << fragRef(WirePtr) << "\n";
    OS << "}";
    uint32_t Id = addFragment("struct _NDR64_USER_MARSHAL_FORMAT", Body);
    Cache[Key] = Id;
    return Id;
  }

  uint32_t getFixedArrayFrag(const TypeRef &ElemType, uint32_t Count,
                             uint8_t DefPtrFC) {
    auto [ElemSz, ElemAl] = TI.computeSizeAndAlign(ElemType);
    ResolvedType ElemR = TI.resolve(ElemType);
    bool IsSimpleElem = NdrTypeIndex::isSimpleScalar(ElemR, {});

    if (IsSimpleElem) {
      std::string Body;
      raw_string_ostream OS(Body);
      OS << "{\n";
      OS << "    0x40,\n"; // FC64_FIX_ARRAY
      OS << "    (NDR64_ALIGNMENT) " << (ElemAl > 0 ? ElemAl - 1 : 0) << ",\n";
      OS << "    { 0, 0, 0, 0, 0, 0, 0, 0 },\n";
      OS << "    (NDR64_UINT8) 0,\n";
      OS << "    (NDR64_UINT32) " << (ElemSz * Count) << "\n";
      OS << "}";
      return addFragment("struct _NDR64_FIX_ARRAY_HEADER_FORMAT", Body);
    }

    CorrScope Empty;
    uint32_t ElemId = emitValueTypeFrag(ElemType, {}, Empty, DefPtrFC);
    std::string TD = "struct {\n"
                     "    struct _NDR64_FIX_ARRAY_HEADER_FORMAT frag1;\n"
                     "    struct _NDR64_ARRAY_ELEMENT_INFO frag2;\n}";
    std::string Body;
    raw_string_ostream OS(Body);
    OS << "{\n";
    OS << "    {\n";
    OS << "        0x40,\n"; // FC64_FIX_ARRAY
    OS << "        (NDR64_ALIGNMENT) " << (ElemAl > 0 ? ElemAl - 1 : 0)
       << ",\n";
    OS << "        { 0, 1, 0, 0, 0, 0, 0, 0 },\n"; // HasElementInfo = 1
    OS << "        (NDR64_UINT8) 0,\n";
    OS << "        (NDR64_UINT32) " << (ElemSz * Count) << "\n";
    OS << "    },\n";
    OS << "    { (NDR64_UINT32) " << ElemSz << ", " << fragRef(ElemId)
       << " }\n";
    OS << "}";
    return addFragment(TD, Body);
  }

  uint32_t getConformantArrayFrag(const TypeRef &ElemType,
                                  const AttributeList &Attrs,
                                  const CorrScope &Scope, uint8_t DefPtrFC) {
    auto [ElemSz, ElemAl] = TI.computeSizeAndAlign(ElemType);
    CorrScope Empty;
    uint32_t ElemId = emitValueTypeFrag(ElemType, {}, Empty, DefPtrFC);

    auto SizeArg = Attrs.getFirstArg("size_is");
    auto MaxArg = Attrs.getFirstArg("max_is");
    auto LenArg = Attrs.getFirstArg("length_is");
    bool HasLen = LenArg.has_value();
    bool IsMaxIs = !SizeArg.has_value() && MaxArg.has_value();
    std::string SizeExpr =
        SizeArg ? *SizeArg : (MaxArg ? *MaxArg : std::string("1"));
    uint32_t SizeCorrId =
        getCorrExprFrag(SizeExpr, Scope, 0x00000001u, /*AddOne=*/IsMaxIs);

    if (HasLen) {
      uint32_t LenCorrId = getCorrExprFrag(*LenArg, Scope, 0x00000001u);
      std::string TD = "struct {\n"
                       "    struct _NDR64_CONF_VAR_ARRAY_HEADER_FORMAT frag1;\n"
                       "    struct _NDR64_ARRAY_ELEMENT_INFO frag2;\n}";
      std::string Body;
      raw_string_ostream OS(Body);
      OS << "{\n";
      OS << "    {\n";
      OS << "        0x42,\n"; // FC64_CONFVAR_ARRAY
      OS << "        (NDR64_ALIGNMENT) " << (ElemAl > 0 ? ElemAl - 1 : 0)
         << ",\n";
      OS << "        { 0, 1, 0, 0, 0, 0, 0, 0 },\n"; // HasElementInfo
      OS << "        (NDR64_UINT8) 0,\n";
      OS << "        (NDR64_UINT32) " << ElemSz << ",\n";
      OS << "        " << fragRef(SizeCorrId) << ",\n";
      OS << "        " << fragRef(LenCorrId) << "\n";
      OS << "    },\n";
      OS << "    { (NDR64_UINT32) " << ElemSz << ", " << fragRef(ElemId)
         << " }\n";
      OS << "}";
      return addFragment(TD, Body);
    }

    std::string TD = "struct {\n"
                     "    struct _NDR64_CONF_ARRAY_HEADER_FORMAT frag1;\n"
                     "    struct _NDR64_ARRAY_ELEMENT_INFO frag2;\n}";
    std::string Body;
    raw_string_ostream OS(Body);
    OS << "{\n";
    OS << "    {\n";
    OS << "        0x41,\n"; // FC64_CONF_ARRAY
    OS << "        (NDR64_ALIGNMENT) " << (ElemAl > 0 ? ElemAl - 1 : 0) << ",\n";
    OS << "        { 0, 1, 0, 0, 0, 0, 0, 0 },\n"; // HasElementInfo
    OS << "        (NDR64_UINT8) 0,\n";
    OS << "        (NDR64_UINT32) " << ElemSz << ",\n";
    OS << "        " << fragRef(SizeCorrId) << "\n";
    OS << "    },\n";
    OS << "    { (NDR64_UINT32) " << ElemSz << ", " << fragRef(ElemId)
       << " }\n";
    OS << "}";
    return addFragment(TD, Body);
  }

  uint32_t getUnionFrag(const StructDecl &SD, const AttributeList &Attrs,
                        const CorrScope &Scope, uint8_t DefPtrFC) {
    auto [UnionSz, UnionAl] = TI.computeStructSizeAndAlign(SD);
    uint8_t SwFC64 = FC64_INT32;
    if (SD.IsEncapsulatedUnion) {
      SwFC64 = mapNdr64BaseType(SD.SwitchType);
    } else if (auto SwT = SD.Attrs.getFirstArg("switch_type")) {
      TypeRef SwTR;
      SwTR.BaseName = *SwT;
      SwFC64 = mapNdr64BaseType(SwTR);
    }

    struct Arm64 {
      int64_t CaseVal = 0;
      uint32_t FragId = 0;
    };
    std::vector<Arm64> Arms;
    std::optional<uint32_t> DefaultArmFragId;

    for (size_t I = 0; I < SD.Fields.size(); ++I) {
      const auto &F = SD.Fields[I];
      CorrScope Empty;
      uint32_t ArmFrag = emitValueTypeFrag(F.Type, F.Attrs, Empty, DefPtrFC);
      if (F.IsDefaultArm || F.Attrs.has("default")) {
        DefaultArmFragId = ArmFrag;
      } else if (!F.CaseValues.empty()) {
        for (int64_t CV : F.CaseValues)
          Arms.push_back({CV, ArmFrag});
      } else if (const Attribute *CaseAttr = F.Attrs.find("case");
                 CaseAttr && !CaseAttr->Args.empty()) {
        for (const auto &Arg : CaseAttr->Args) {
          int64_t CV = static_cast<int64_t>(I + 1);
          StringRef(Arg).trim().getAsInteger(0, CV);
          Arms.push_back({CV, ArmFrag});
        }
      } else {
        Arms.push_back({static_cast<int64_t>(I + 1), ArmFrag});
      }
    }

    uint32_t SwitchCorrId = 0;
    if (!SD.IsEncapsulatedUnion) {
      std::string SwExpr = Attrs.getFirstArg("switch_is").value_or("0");
      SwitchCorrId = getCorrExprFrag(SwExpr, Scope, 0x00000001u);
    }

    std::string TD;
    raw_string_ostream TDOS(TD);
    TDOS << "struct {\n";
    TDOS << (SD.IsEncapsulatedUnion
                 ? "    struct _NDR64_ENCAPSULATED_UNION frag1;\n"
                 : "    struct _NDR64_NON_ENCAPSULATED_UNION frag1;\n");
    TDOS << "    struct _NDR64_UNION_ARM_SELECTOR frag2;\n";
    for (size_t I = 0; I < Arms.size(); ++I)
      TDOS << "    struct _NDR64_UNION_ARM frag" << (I + 3) << ";\n";
    if (DefaultArmFragId)
      TDOS << "    PNDR64_FORMAT frag" << (Arms.size() + 3) << ";\n}";
    else
      TDOS << "    NDR64_UINT32 frag" << (Arms.size() + 3) << ";\n}";

    std::string Body;
    raw_string_ostream OS(Body);
    OS << "{\n";
    if (SD.IsEncapsulatedUnion) {
      auto [SwSz, SwAl] = TI.computeSizeAndAlign(SD.SwitchType);
      (void)SwAl;
      uint32_t UnionOff = static_cast<uint32_t>(alignTo(SwSz, UnionAl));
      OS << "    { 0x50, (NDR64_UINT8) " << (UnionAl > 0 ? UnionAl - 1 : 0)
         << ", (NDR64_UINT8) 0, " << fmtHexByte(SwFC64)
         << ", (NDR64_UINT32) " << UnionOff << ", (NDR64_UINT32) " << UnionSz
         << ", (NDR64_UINT32) 0 },\n";
    } else {
      OS << "    { 0x51, (NDR64_UINT8) " << (UnionAl > 0 ? UnionAl - 1 : 0)
         << ", (NDR64_UINT8) 0, " << fmtHexByte(SwFC64)
         << ", (NDR64_UINT32) " << UnionSz << ", " << fragRef(SwitchCorrId)
         << ", (NDR64_UINT32) 0 },\n";
    }
    OS << "    { (NDR64_UINT8) 0, (NDR64_UINT8) "
       << (UnionAl > 0 ? UnionAl - 1 : 0)
       << ", (NDR64_UINT16) 0, (NDR64_UINT32) " << Arms.size() << " },\n";
    for (const auto &A : Arms) {
      OS << "    { (NDR64_INT64) " << A.CaseVal << ", " << fragRef(A.FragId)
         << ", (NDR64_UINT32) 0 },\n";
    }
    if (DefaultArmFragId)
      OS << "    " << fragRef(*DefaultArmFragId) << "\n";
    else
      OS << "    (NDR64_UINT32) 0xffffffff\n"; // no default arm
    OS << "}";
    return addFragment(TD, Body);
  }

  bool structHasAnyPointer(const StructDecl &SD,
                           StringSet<> &Visited) const {
    std::string Name = SD.effectiveName();
    if (!Name.empty() && !Visited.insert(Name).second)
      return false;
    for (const auto &F : SD.Fields) {
      ResolvedType R = TI.resolve(F.Type);
      if (R.Effective.PointerDepth > 0 || R.IsInterfacePtr ||
          F.Attrs.has("iid_is"))
        return true;
      if (R.Struct && !R.Struct->IsUnion &&
          structHasAnyPointer(*R.Struct, Visited))
        return true;
    }
    return false;
  }

  bool structNeedsBogus(const StructDecl &SD, StringSet<> &Visited) const {
    std::string Name = SD.effectiveName();
    if (!Name.empty() && !Visited.insert(Name).second)
      return false;
    for (const auto &F : SD.Fields) {
      ResolvedType R = TI.resolve(F.Type);
      if (R.IsUserMarshal && R.Effective.PointerDepth == 0)
        return true;
      if (R.IsInterfacePtr || F.Attrs.has("iid_is"))
        return true;
      if (!R.Effective.ArrayDims.empty()) {
        TypeRef Elem = R.Effective;
        Elem.IsArray = false;
        Elem.ArrayDims.clear();
        Elem.ArraySizeExpr.clear();
        if (!NdrTypeIndex::isSimpleScalar(TI.resolve(Elem), {}))
          return true;
      }
      if (R.Effective.PointerDepth == 0 && R.Struct) {
        if (R.Struct->IsUnion)
          return true;
        StringSet<> SubPtrVis;
        if (structHasAnyPointer(*R.Struct, SubPtrVis))
          return true;
        if (structNeedsBogus(*R.Struct, Visited))
          return true;
      }
    }
    return false;
  }

  uint32_t getStructFrag(const StructDecl &SD, uint8_t DefPtrFC) {
    std::string Key = "st:" + SD.effectiveName();
    if (auto It = Cache.find(Key); It != Cache.end())
      return It->second;

    // Pre-allocate and register the fragment ID before recursing into fields
    // so self-referential / mutually-recursive structs terminate cleanly.
    uint32_t Id = reserveFragmentId();
    Cache[Key] = Id;

    auto StructLayout = TI.computeStructSizeAndAlign(SD);
    uint32_t MemSz = StructLayout.first;
    uint32_t MemAl = StructLayout.second;
    auto FieldOffs = TI.computeStructFieldOffsets(SD);
    CorrScope FieldScope = TI.buildStructFieldScope(SD);

    StringSet<> BogusVis;
    bool NeedsBogus = structNeedsBogus(SD, BogusVis);

    struct PtrField64 {
      uint32_t Offset = 0;
      uint8_t PtrFC64 = FC64_UP;
      uint32_t PointeeId = 0;
    };
    struct Member64 {
      enum Kind { Simple, Pointer, EmbeddedComplex } K = Simple;
      uint8_t SimpleFC64 = FC64_INT32;
      uint32_t EmbeddedFragId = 0;
    };
    std::vector<PtrField64> PtrFields;
    std::vector<Member64> Members(SD.Fields.size());

    for (size_t I = 0; I < SD.Fields.size(); ++I) {
      const auto &F = SD.Fields[I];
      ResolvedType R = TI.resolve(F.Type);
      FieldScope.CurrentFieldOffset = FieldOffs[I];
      if (R.IsInterfacePtr || F.Attrs.has("iid_is")) {
        uint8_t PtrFC64 = NdrTypeIndex::ndr20PtrToNdr64(
            NdrTypeIndex::getAttrPtrFC(F.Attrs, DefPtrFC));
        uint32_t IPId = getInterfacePtrFrag(R.InterfaceGuid, F.Attrs, FieldScope);
        PtrFields.push_back({FieldOffs[I], PtrFC64, IPId});
        Members[I].K = Member64::Pointer;
      } else if (R.Effective.PointerDepth > 0) {
        uint8_t PtrFC64 = NdrTypeIndex::ndr20PtrToNdr64(
            NdrTypeIndex::getAttrPtrFC(F.Attrs, DefPtrFC));
        uint32_t PointeeId = 0;
        if (NdrTypeIndex::hasStringAttr(F.Type, F.Attrs) &&
            R.Effective.PointerDepth == 1) {
          PointeeId =
              getConformantStringFrag(!isAnsiCharBase(R.Effective.BaseName));
        } else if ((F.Attrs.has("size_is") || F.Attrs.has("max_is") ||
                    F.Attrs.has("length_is")) &&
                   R.Effective.PointerDepth == 1) {
          TypeRef Elem = R.Effective;
          Elem.PointerDepth -= 1;
          FieldScope.FieldIsPointerToArray = true;
          PointeeId = getConformantArrayFrag(Elem, F.Attrs, FieldScope, DefPtrFC);
          FieldScope.FieldIsPointerToArray = false;
        } else {
          TypeRef Pointee = R.Effective;
          Pointee.PointerDepth -= 1;
          PointeeId = emitValueTypeFrag(Pointee, {}, FieldScope, DefPtrFC);
        }
        PtrFields.push_back({FieldOffs[I], PtrFC64, PointeeId});
        Members[I].K = Member64::Pointer;
      } else if (NdrTypeIndex::isSimpleScalar(R, F.Attrs)) {
        Members[I].K = Member64::Simple;
        Members[I].SimpleFC64 =
            R.Enum ? FC64_INT32 : mapNdr64BaseType(R.Effective);
      } else if (NeedsBogus) {
        Members[I].K = Member64::EmbeddedComplex;
        Members[I].EmbeddedFragId =
            emitValueTypeFrag(F.Type, F.Attrs, FieldScope, DefPtrFC);
      }
    }

    if (NeedsBogus) {
      uint32_t PtrLayoutFragId = 0;
      if (!PtrFields.empty()) {
        std::string PTD;
        raw_string_ostream PTDOS(PTD);
        PTDOS << "struct {\n";
        for (size_t I = 0; I < PtrFields.size(); ++I)
          PTDOS << "    struct _NDR64_POINTER_FORMAT frag" << (I + 1) << ";\n";
        PTDOS << "}";
        std::string PBody;
        raw_string_ostream POS(PBody);
        POS << "{\n";
        for (size_t I = 0; I < PtrFields.size(); ++I) {
          POS << "    { " << fmtHexByte(PtrFields[I].PtrFC64)
              << ", 0, 0, " << fragRef(PtrFields[I].PointeeId) << " }"
              << (I + 1 < PtrFields.size() ? "," : "") << "\n";
        }
        POS << "}";
        PtrLayoutFragId = addFragment(std::move(PTD), std::move(PBody));
      }

      struct LayoutElem {
        enum Kind { Simple, MemPad, EmbeddedComplex, End } K;
        uint8_t FC64 = 0;
        uint16_t PadBytes = 0;
        uint32_t ComplexFragId = 0;
      };
      std::vector<LayoutElem> LayoutElems;
      uint32_t Cur = 0;
      for (size_t I = 0; I < SD.Fields.size(); ++I) {
        if (FieldOffs[I] > Cur)
          LayoutElems.push_back(
              {LayoutElem::MemPad, FC64_MEMPAD,
               static_cast<uint16_t>(FieldOffs[I] - Cur), 0});
        if (Members[I].K == Member64::Pointer) {
          LayoutElems.push_back({LayoutElem::Simple, FC64_POINTER, 0, 0});
        } else if (Members[I].K == Member64::Simple) {
          LayoutElems.push_back(
              {LayoutElem::Simple, Members[I].SimpleFC64, 0, 0});
        } else {
          LayoutElems.push_back({LayoutElem::EmbeddedComplex,
                                 FC64_EMBEDDED_COMPLEX, 0,
                                 Members[I].EmbeddedFragId});
        }
        auto [FSz, FAl] = TI.computeSizeAndAlign(SD.Fields[I].Type);
        (void)FAl;
        Cur = FieldOffs[I] + FSz;
      }
      if (MemSz > Cur)
        LayoutElems.push_back({LayoutElem::MemPad, FC64_MEMPAD,
                               static_cast<uint16_t>(MemSz - Cur), 0});
      LayoutElems.push_back({LayoutElem::End, FC64_END, 0, 0});

      std::string TD;
      raw_string_ostream TDOS(TD);
      TDOS << "struct {\n";
      TDOS << "    struct _NDR64_BOGUS_STRUCTURE_HEADER_FORMAT frag1;\n";
      TDOS << "    struct {\n";
      for (size_t I = 0; I < LayoutElems.size(); ++I) {
        switch (LayoutElems[I].K) {
        case LayoutElem::MemPad:
          TDOS << "        struct _NDR64_MEMPAD_FORMAT frag" << (I + 1)
               << ";\n";
          break;
        case LayoutElem::EmbeddedComplex:
          TDOS << "        struct _NDR64_EMBEDDED_COMPLEX_FORMAT frag"
               << (I + 1) << ";\n";
          break;
        case LayoutElem::Simple:
        case LayoutElem::End:
          TDOS << "        struct _NDR64_SIMPLE_MEMBER_FORMAT frag" << (I + 1)
               << ";\n";
          break;
        }
      }
      TDOS << "    } frag2;\n}";

      std::string Body;
      raw_string_ostream OS(Body);
      OS << "{\n";
      OS << "    {\n";
      OS << "        " << fmtHexByte(FC64_BOGUS_STRUCT) << ",\n";
      OS << "        (NDR64_ALIGNMENT) " << (MemAl > 0 ? MemAl - 1 : 0)
         << ",\n";
      OS << "        { " << (PtrFields.empty() ? 0 : 1)
         << ", 1, 0, 0, 0, 0, 0, 0 },\n";
      OS << "        (NDR64_UINT8) 0,\n";
      OS << "        (NDR64_UINT32) " << MemSz << ",\n";
      OS << "        0,\n";
      OS << "        0,\n";
      OS << "        "
         << (PtrLayoutFragId ? fragRef(PtrLayoutFragId) : std::string("0"))
         << "\n";
      OS << "    },\n";
      OS << "    {\n";
      for (size_t I = 0; I < LayoutElems.size(); ++I) {
        const auto &LE = LayoutElems[I];
        switch (LE.K) {
        case LayoutElem::MemPad:
          OS << "        { " << fmtHexByte(LE.FC64)
             << ", (NDR64_UINT8) 0, (NDR64_UINT16) " << LE.PadBytes
             << ", (NDR64_UINT32) 0 }";
          break;
        case LayoutElem::EmbeddedComplex:
          OS << "        { " << fmtHexByte(LE.FC64)
             << ", (NDR64_UINT8) 0, (NDR64_UINT16) 0, "
             << fragRef(LE.ComplexFragId) << " }";
          break;
        case LayoutElem::Simple:
        case LayoutElem::End:
          OS << "        { " << fmtHexByte(LE.FC64)
             << ", (NDR64_UINT8) 0, (NDR64_UINT16) 0, (NDR64_UINT32) 0 }";
          break;
        }
        if (I + 1 < LayoutElems.size())
          OS << ",";
        OS << "\n";
      }
      OS << "    }\n}";
      fillFragment(Id, std::move(TD), std::move(Body));
      return Id;
    }

    if (PtrFields.empty()) {
      std::string Body;
      raw_string_ostream OS(Body);
      OS << "{\n";
      OS << "    0x30,\n"; // FC64_STRUCT
      OS << "    (NDR64_ALIGNMENT) " << (MemAl > 0 ? MemAl - 1 : 0) << ",\n";
      OS << "    { 0, 0, 0, 0, 0, 0, 0, 0 },\n";
      OS << "    (NDR64_UINT8) 0,\n";
      OS << "    (NDR64_UINT32) " << MemSz << "\n";
      OS << "}";
      fillFragment(Id, "struct _NDR64_STRUCTURE_HEADER_FORMAT",
                   std::move(Body));
    } else {
      std::string TD;
      raw_string_ostream TDOS(TD);
      TDOS << "struct {\n";
      TDOS << "    struct _NDR64_STRUCTURE_HEADER_FORMAT frag1;\n";
      TDOS << "    struct {\n";
      unsigned Sub = 1;
      for (size_t I = 0; I < PtrFields.size(); ++I) {
        TDOS << "        struct _NDR64_NO_REPEAT_FORMAT frag" << Sub++ << ";\n";
        TDOS << "        struct _NDR64_POINTER_INSTANCE_HEADER_FORMAT frag"
             << Sub++ << ";\n";
        TDOS << "        struct _NDR64_POINTER_FORMAT frag" << Sub++ << ";\n";
      }
      TDOS << "        NDR64_FORMAT_CHAR frag" << Sub << ";\n";
      TDOS << "    } frag2;\n}";

      std::string Body;
      raw_string_ostream OS(Body);
      OS << "{\n";
      OS << "    {\n";
      OS << "        0x31,\n"; // FC64_PSTRUCT
      OS << "        (NDR64_ALIGNMENT) " << (MemAl > 0 ? MemAl - 1 : 0) << ",\n";
      OS << "        { 1, 0, 0, 0, 0, 0, 0, 0 },\n"; // HasPointerInfo
      OS << "        (NDR64_UINT8) 0,\n";
      OS << "        (NDR64_UINT32) " << MemSz << "\n";
      OS << "    },\n";
      OS << "    {\n";
      for (const auto &PF : PtrFields) {
        OS << "        { 0x80, 0, 0, 0 },\n"; // FC64_NO_REPEAT
        OS << "        { (NDR64_UINT32) " << PF.Offset << ", 0 },\n";
        OS << "        { " << fmtHexByte(PF.PtrFC64)
           << ", 0, 0, " << fragRef(PF.PointeeId) << " },\n";
      }
      OS << "        0x93\n"; // FC64_END
      OS << "    }\n}";
      fillFragment(Id, std::move(TD), std::move(Body));
    }

    return Id;
  }

  uint32_t emitValueTypeFrag(const TypeRef &Raw, const AttributeList &Attrs,
                             const CorrScope &Scope, uint8_t DefPtrFC) {
    ResolvedType R = TI.resolve(Raw);

    if (!R.Effective.ArrayDims.empty()) {
      uint32_t Count = TI.parseArrayElementCount(R.Effective);
      TypeRef Elem = R.Effective;
      Elem.IsArray = false;
      Elem.ArrayDims.clear();
      Elem.ArraySizeExpr.clear();
      if (Count > 0)
        return getFixedArrayFrag(Elem, Count, DefPtrFC);
    }

    if (R.IsUserMarshal && R.Effective.PointerDepth == 0)
      return getUserMarshalFrag(R.UserMarshalLocalName, R.UserMarshalWireType,
                                Raw);

    if ((R.IsInterfacePtr || Attrs.has("iid_is")) &&
        R.Effective.PointerDepth <= 1)
      return getInterfacePtrFrag(R.InterfaceGuid, Attrs, Scope);

    if (R.Effective.PointerDepth > 0) {
      uint8_t PtrFC64 = NdrTypeIndex::ndr20PtrToNdr64(
          NdrTypeIndex::getAttrPtrFC(Attrs, DefPtrFC));
      if (NdrTypeIndex::hasStringAttr(Raw, Attrs) &&
          R.Effective.PointerDepth == 1) {
        uint32_t StrId =
            getConformantStringFrag(!isAnsiCharBase(R.Effective.BaseName));
        return getPointerFrag(PtrFC64, 0, StrId);
      }
      if ((Attrs.has("size_is") || Attrs.has("max_is") ||
           Attrs.has("length_is")) &&
          R.Effective.PointerDepth == 1) {
        TypeRef Elem = R.Effective;
        Elem.PointerDepth -= 1;
        uint32_t ArrId = getConformantArrayFrag(Elem, Attrs, Scope, DefPtrFC);
        return getPointerFrag(PtrFC64, 0, ArrId);
      }
      TypeRef Pointee = R.Effective;
      Pointee.PointerDepth -= 1;
      uint32_t InnerId = emitValueTypeFrag(Pointee, Attrs, Scope, DefPtrFC);
      return getPointerFrag(PtrFC64, 0, InnerId);
    }

    if (R.Struct) {
      if (R.Struct->IsUnion)
        return getUnionFrag(*R.Struct, Attrs, Scope, DefPtrFC);
      return getStructFrag(*R.Struct, DefPtrFC);
    }

    return getBaseTypeFrag(R.Enum ? FC64_INT32 : mapNdr64BaseType(R.Effective));
  }

  /// Build an NDR64 procedure fragment and return its fragment ID.
  uint32_t addProc(const MethodDecl &M, const InterfaceDecl &Itf,
                   bool IsObject) {
    uint8_t DefPtrFC = NdrTypeIndex::getDefaultPtrFC(Itf);
    ProcLayout Layout =
        computeProcLayout(TI, M, Itf, IsObject, /*PtrSize=*/8);

    struct BuiltParam64 {
      uint32_t TypeFragId = 0;
      bool MustSize = false;
      bool MustFree = false;
      bool IsIn = false;
      bool IsOut = false;
      bool IsReturn = false;
      bool IsBasetype = false;
      bool IsByValue = false;
      bool IsSimpleRef = false;
      uint32_t StackOff = 0;
    };
    std::vector<BuiltParam64> Params64;
    bool ClientMustSize = false;
    bool ServerMustSize = false;
    bool HasCltCorr = false;
    bool HasSrvCorr = false;
    uint8_t NextCtxOrdinal = 0;
    uint8_t ExplicitCtxOrdinal = 0;

    for (size_t I = 0; I < M.Params.size(); ++I) {
      if (static_cast<int>(I) == Layout.ExplicitPrimIdx)
        continue;
      const auto &P = M.Params[I];
      ResolvedType R = TI.resolve(P.Type);
      bool IsIn = P.Attrs.has("in") || !P.Attrs.has("out");
      bool IsOut = P.Attrs.has("out");
      bool HasCorr = P.Attrs.has("size_is") || P.Attrs.has("length_is") ||
                     P.Attrs.has("max_is") || P.Attrs.has("switch_is") ||
                     P.Attrs.has("iid_is");
      if (HasCorr) {
        if (IsIn)
          HasSrvCorr = true;
        if (IsOut)
          HasCltCorr = true;
      }

      BuiltParam64 BP;
      BP.IsIn = IsIn;
      BP.IsOut = IsOut;
      BP.StackOff = Layout.ParamStackOffs[I];

      if (R.IsContextHandle) {
        uint8_t Ord = NextCtxOrdinal++;
        if (static_cast<int>(I) == Layout.ExplicitCtxIdx)
          ExplicitCtxOrdinal = Ord;
        bool ViaPtr = R.Effective.PointerDepth > 0;
        uint8_t CFlags = (ViaPtr ? 0x80u : 0x00u) | (IsIn ? 0x40u : 0x00u) |
                         (IsOut ? 0x20u : 0x00u) | (IsIn ? 0x01u : 0x00u);
        BP.TypeFragId = getContextHandleFrag(R.ContextHandleName, CFlags, Ord);
        BP.IsSimpleRef = ViaPtr;
      } else if (R.IsUserMarshal) {
        if (IsIn)
          ClientMustSize = true;
        if (IsOut)
          ServerMustSize = true;
        BP.MustSize = true;
        BP.MustFree = true;
        uint32_t UMId = getUserMarshalFrag(R.UserMarshalLocalName,
                                           R.UserMarshalWireType, P.Type);
        if (R.Effective.PointerDepth == 0) {
          BP.IsByValue = true;
          BP.TypeFragId = UMId;
        } else if (R.Effective.PointerDepth == 1) {
          BP.IsSimpleRef = true;
          BP.TypeFragId = UMId;
        } else {
          BP.TypeFragId = getPointerFrag(
              NdrTypeIndex::ndr20PtrToNdr64(
                  NdrTypeIndex::getAttrPtrFC(P.Attrs, FC_RP)),
              0, UMId);
        }
      } else if (NdrTypeIndex::isSimpleScalar(R, P.Attrs)) {
        BP.IsBasetype = true;
        BP.IsByValue = true;
        BP.TypeFragId =
            getBaseTypeFrag(R.Enum ? FC64_INT32 : mapNdr64BaseType(R.Effective));
      } else if (R.IsInterfacePtr || P.Attrs.has("iid_is")) {
        if (IsIn)
          ClientMustSize = true;
        if (IsOut)
          ServerMustSize = true;
        BP.MustSize = true;
        BP.MustFree = true;
        uint32_t IPId =
            getInterfacePtrFrag(R.InterfaceGuid, P.Attrs, Layout.ParamScope);
        if (R.Effective.PointerDepth <= 1) {
          BP.TypeFragId = IPId;
        } else {
          BP.IsSimpleRef = true;
          BP.TypeFragId = IPId;
        }
      } else if (R.Effective.PointerDepth == 1 &&
                 NdrTypeIndex::getAttrPtrFC(P.Attrs, FC_RP) == FC_RP) {
        BP.IsSimpleRef = true;
        if (NdrTypeIndex::hasStringAttr(P.Type, P.Attrs)) {
          if (IsIn)
            ClientMustSize = true;
          if (IsOut)
            ServerMustSize = true;
          BP.MustSize = true;
          BP.MustFree = true;
          BP.TypeFragId =
              getConformantStringFrag(!isAnsiCharBase(R.Effective.BaseName));
        } else if (P.Attrs.has("size_is") || P.Attrs.has("max_is") ||
                   P.Attrs.has("length_is")) {
          if (IsIn)
            ClientMustSize = true;
          if (IsOut)
            ServerMustSize = true;
          BP.MustSize = true;
          BP.MustFree = true;
          TypeRef Elem = R.Effective;
          Elem.PointerDepth = 0;
          BP.TypeFragId =
              getConformantArrayFrag(Elem, P.Attrs, Layout.ParamScope, DefPtrFC);
        } else {
          TypeRef Pointee = R.Effective;
          Pointee.PointerDepth = 0;
          ResolvedType PR = TI.resolve(Pointee);
          if (NdrTypeIndex::isSimpleScalar(PR, {})) {
            BP.IsBasetype = true;
            BP.TypeFragId = getBaseTypeFrag(
                PR.Enum ? FC64_INT32 : mapNdr64BaseType(PR.Effective));
          } else {
            if (IsIn)
              ClientMustSize = true;
            if (IsOut)
              ServerMustSize = true;
            BP.MustSize = true;
            BP.MustFree = true;
            BP.TypeFragId =
                emitValueTypeFrag(Pointee, P.Attrs, Layout.ParamScope, DefPtrFC);
          }
        }
      } else if (R.Effective.PointerDepth == 0) {
        if (IsIn)
          ClientMustSize = true;
        if (IsOut)
          ServerMustSize = true;
        BP.MustSize = true;
        BP.MustFree = true;
        BP.IsByValue = true;
        BP.TypeFragId =
            emitValueTypeFrag(P.Type, P.Attrs, Layout.ParamScope, DefPtrFC);
      } else {
        if (IsIn)
          ClientMustSize = true;
        if (IsOut)
          ServerMustSize = true;
        BP.MustSize = true;
        BP.MustFree = true;
        BP.TypeFragId =
            emitValueTypeFrag(P.Type, P.Attrs, Layout.ParamScope, DefPtrFC);
      }

      Params64.push_back(BP);
    }

    if (Layout.HasReturn) {
      ResolvedType RetR = TI.resolve(M.ReturnType);
      bool IsScalarRet = NdrTypeIndex::isSimpleScalar(RetR, {});
      bool IsErr = M.ReturnType.BaseName == "error_status_t" ||
                   (Layout.HasCommOrFault && IsScalarRet);
      BuiltParam64 RetBP;
      RetBP.IsOut = true;
      RetBP.IsReturn = true;
      RetBP.StackOff = Layout.ReturnStackOff;
      if (IsErr || IsScalarRet) {
        RetBP.IsBasetype = true;
        RetBP.IsByValue = true;
        RetBP.TypeFragId = getBaseTypeFrag(
            IsErr ? FC64_ERROR_STATUS_T
                  : (RetR.Enum ? FC64_INT32 : mapNdr64BaseType(RetR.Effective)));
      } else if (RetR.IsContextHandle) {
        RetBP.TypeFragId = getContextHandleFrag(
            RetR.ContextHandleName, 0x20u /*IsOut*/, NextCtxOrdinal++);
      } else {
        ServerMustSize = true;
        RetBP.MustSize = true;
        RetBP.MustFree = true;
        if (RetR.IsUserMarshal && RetR.Effective.PointerDepth == 0) {
          RetBP.IsByValue = true;
          RetBP.TypeFragId = getUserMarshalFrag(
              RetR.UserMarshalLocalName, RetR.UserMarshalWireType, M.ReturnType);
        } else {
          RetBP.IsByValue =
              (RetR.Effective.PointerDepth == 0 && !RetR.IsInterfacePtr);
          RetBP.TypeFragId =
              emitValueTypeFrag(M.ReturnType, {}, Layout.ParamScope, DefPtrFC);
        }
      }
      Params64.push_back(RetBP);
    }

    bool HasBindExt =
        (!IsObject && (Layout.ExplicitPrimIdx >= 0 || Layout.ExplicitCtxIdx >= 0));
    uint32_t HandleBits = 3; // NDR64_FC_AUTO_HANDLE
    if (!IsObject) {
      if (HasBindExt)
        HandleBits = 0; // NDR64_FC_EXPLICIT_HANDLE
      else if (Itf.HandleKind == RpcHandleKind::Implicit)
        HandleBits = 2; // NDR64_FC_BIND_PRIMITIVE
      else
        HandleBits = 3; // NDR64_FC_AUTO_HANDLE
    }

    uint32_t ProcFlags =
        HandleBits | 0x00000040u | // IsInterpreted
        (IsObject ? 0x00000100u : 0u) |
        (ServerMustSize ? 0x00020000u : 0u) |
        (ClientMustSize ? 0x00040000u : 0u) |
        (Layout.HasReturn ? 0x00080000u : 0u) |
        (HasSrvCorr ? 0x00200000u : 0u) |
        (HasCltCorr ? 0x00400000u : 0u) |
        (HasBindExt ? 0x01000000u : 0u) |
        (Layout.HasBigByVal ? 0x02000000u : 0u);

    std::string TD;
    raw_string_ostream TDOS(TD);
    TDOS << "struct {\n";
    unsigned FieldIdx = 1;
    TDOS << "    struct _NDR64_PROC_FORMAT frag" << FieldIdx++ << ";\n";
    if (HasBindExt)
      TDOS << "    struct _NDR64_BIND_AND_NOTIFY_EXTENSION frag" << FieldIdx++
           << ";\n";
    for (size_t I = 0; I < Params64.size(); ++I)
      TDOS << "    struct _NDR64_PARAM_FORMAT frag" << FieldIdx++ << ";\n";
    TDOS << "}";

    std::string Body;
    raw_string_ostream OS(Body);
    OS << "{\n";
    OS << "    {\n";
    OS << formatv("        (NDR64_UINT32) 0x{0:x-},\n", ProcFlags);
    OS << "        (NDR64_UINT32) " << Layout.TotalStackSize << ",\n";
    OS << "        (NDR64_UINT32) "
       << (ClientMustSize ? 0u : static_cast<uint32_t>(8 * (M.Params.size() + 1)))
       << ",\n";
    OS << "        (NDR64_UINT32) " << (ServerMustSize ? 0u : 8u) << ",\n";
    OS << "        (NDR64_UINT16) 0,\n";
    OS << "        (NDR64_UINT16) " << Layout.FloatArgMask << ",\n";
    OS << "        (NDR64_UINT16) " << Params64.size() << ",\n";
    OS << "        (NDR64_UINT16) " << (HasBindExt ? 8 : 0) << "\n";
    OS << "    }";

    if (HasBindExt) {
      OS << ",\n    {\n        {\n";
      if (Layout.ExplicitPrimIdx >= 0) {
        OS << "            0x72,\n"; // FC64_BIND_PRIMITIVE
        OS << "            (NDR64_UINT8) 0,\n";
        OS << "            " << Layout.ParamStackOffs[Layout.ExplicitPrimIdx]
           << ",\n";
        OS << "            (NDR64_UINT8) 0,\n";
        OS << "            (NDR64_UINT8) 0\n";
      } else {
        uint8_t RundownIdx = Aux.getOrAddRundown(Layout.ExplicitCtxName);
        OS << "            0x70,\n"; // FC64_BIND_CONTEXT
        OS << "            (NDR64_UINT8) "
           << static_cast<unsigned>(Layout.ExplicitCtxFlags) << ",\n";
        OS << "            " << Layout.ParamStackOffs[Layout.ExplicitCtxIdx]
           << ",\n";
        OS << "            (NDR64_UINT8) " << static_cast<unsigned>(RundownIdx)
           << ",\n";
        OS << "            (NDR64_UINT8) "
           << static_cast<unsigned>(ExplicitCtxOrdinal) << "\n";
      }
      OS << "        },\n        (NDR64_UINT16) 0\n    }";
    }

    for (const auto &BP : Params64) {
      OS << ",\n    {\n";
      OS << "        " << fragRef(BP.TypeFragId) << ",\n";
      OS << "        { " << (BP.MustSize ? 1 : 0) << ", "
         << (BP.MustFree ? 1 : 0) << ", 0, " << (BP.IsIn ? 1 : 0) << ", "
         << (BP.IsOut ? 1 : 0) << ", " << (BP.IsReturn ? 1 : 0) << ", "
         << (BP.IsBasetype ? 1 : 0) << ", " << (BP.IsByValue ? 1 : 0) << ", "
         << (BP.IsSimpleRef ? 1 : 0) << ", 0, 0, 0, 0, 0, 0 },\n";
      OS << "        (NDR64_UINT16) 0,\n";
      OS << "        " << BP.StackOff << "\n";
      OS << "    }";
    }
    OS << "\n}";
    return addFragment(TD, Body);
  }

  void emitFragments(raw_ostream &OS) const {
    OS << "#include \"ndr64types.h\"\n";
    OS << "#include \"pshpack8.h\"\n";
    OS << "#ifdef __cplusplus\nnamespace {\n#endif\n\n";

    // Forward declarations for all fragments so references work in any order.
    for (const auto &F : Frags) {
      OS << "typedef " << F.TypedefDecl << " __midl_frag" << F.Id << "_t;\n";
      OS << "#if defined(__clang__) && !defined(__cplusplus)\n";
      OS << "static const __midl_frag" << F.Id << "_t __midl_frag" << F.Id
         << ";\n";
      OS << "#else\n";
      OS << "extern const __midl_frag" << F.Id << "_t __midl_frag" << F.Id
         << ";\n";
      OS << "#endif\n\n";
    }

    for (const auto &F : Frags) {
      OS << "static const __midl_frag" << F.Id << "_t __midl_frag" << F.Id
         << " =\n"
         << F.DefBody << ";\n\n";
    }

    OS << "#ifdef __cplusplus\n}\n#endif\n";
    OS << "#include \"poppack.h\"\n\n";
  }
};

static void emitByteArray(raw_ostream &OS, const std::vector<uint8_t> &Bytes) {
  for (size_t I = 0; I < Bytes.size(); ++I) {
    if (I % 12 == 0)
      OS << "        ";
    OS << formatv("0x{0:x-2}", Bytes[I]);
    if (I + 1 < Bytes.size())
      OS << ", ";
    if ((I + 1) % 12 == 0 || I + 1 == Bytes.size())
      OS << "\n";
  }
}

static void emitUserMarshalTable(raw_ostream &OS,
                                 const std::vector<std::string> &Names,
                                 bool IsNdr64) {
  if (Names.empty())
    return;
  StringRef Suffix = IsNdr64 ? "64" : "";
  StringRef TableName =
      IsNdr64 ? "NDR64_UserMarshalRoutines" : "UserMarshalRoutines";
  OS << "static const USER_MARSHAL_ROUTINE_QUADRUPLE " << TableName << "["
     << Names.size() << "] =\n{\n";
  for (size_t I = 0; I < Names.size(); ++I) {
    const std::string &N = Names[I];
    OS << "    {\n";
    OS << "        (USER_MARSHAL_SIZING_ROUTINE)" << N << "_UserSize" << Suffix
       << ",\n";
    OS << "        (USER_MARSHAL_MARSHALLING_ROUTINE)" << N << "_UserMarshal"
       << Suffix << ",\n";
    OS << "        (USER_MARSHAL_UNMARSHALLING_ROUTINE)" << N
       << "_UserUnmarshal" << Suffix << ",\n";
    OS << "        (USER_MARSHAL_FREEING_ROUTINE)" << N << "_UserFree" << Suffix
       << "\n";
    OS << "    }" << (I + 1 < Names.size() ? "," : "") << "\n";
  }
  OS << "};\n\n";
}

static void emitRundownTable(raw_ostream &OS,
                             const std::vector<std::string> &Names) {
  if (Names.empty())
    return;
  OS << "static const NDR_RUNDOWN RundownRoutines[] =\n{\n";
  for (size_t I = 0; I < Names.size(); ++I) {
    OS << "    " << Names[I] << "_rundown"
       << (I + 1 < Names.size() ? "," : "") << "\n";
  }
  OS << "};\n\n";
}

static void emitExprEvalTable(
    raw_ostream &OS, const std::vector<StubAuxTables::ExprEvalEntry> &Entries) {
  if (Entries.empty())
    return;
  for (size_t I = 0; I < Entries.size(); ++I) {
    OS << "static void __RPC_USER __midl_expr_eval_" << I
       << "( PMIDL_STUB_MESSAGE pStubMsg )\n{\n";
    OS << "    pStubMsg->Offset = 0;\n";
    OS << "    pStubMsg->MaxCount = (ULONG_PTR)( *(*(const "
       << Entries[I].CBaseType
       << " * const *)(pStubMsg->StackTop + " << Entries[I].Offset
       << ")) + 1 );\n";
    OS << "}\n\n";
  }
  OS << "static const EXPR_EVAL ExprEvalRoutines[] =\n{\n";
  for (size_t I = 0; I < Entries.size(); ++I) {
    OS << "    __midl_expr_eval_" << I
       << (I + 1 < Entries.size() ? "," : "") << "\n";
  }
  OS << "};\n\n";
}

static void emitTransferSyntaxes(raw_ostream &OS, bool WithNdr64) {
  OS << "static const RPC_SYNTAX_IDENTIFIER _RpcTransferSyntax_2_0 =\n";
  OS << kNdr20SyntaxInit << ";\n";
  if (WithNdr64) {
    OS << "static const RPC_SYNTAX_IDENTIFIER _NDR64_RpcTransferSyntax_1_0 =\n";
    OS << kNdr64SyntaxInit << ";\n";
  }
  OS << "\n";
}

static void emitFormatStringStructs(raw_ostream &OS, StringRef CStem,
                                    const NdrFormatBuilder &Ndr,
                                    const StubAuxTables &Aux, bool UseNdr64,
                                    bool IncludeExpr, bool IncludeRundown) {
  OS << "#define TYPE_FORMAT_STRING_SIZE   " << Ndr.TypeFmt.size() << "\n";
  OS << "#define PROC_FORMAT_STRING_SIZE   " << Ndr.ProcFmt.size() << "\n";
  if (IncludeExpr)
    OS << "#define EXPR_FORMAT_STRING_SIZE   1\n";
  OS << "#define WIRE_MARSHAL_TABLE_SIZE   " << Aux.UserMarshalTypes.size()
     << "\n\n";

  OS << "typedef struct _" << CStem << "_MIDL_TYPE_FORMAT_STRING\n{\n";
  OS << "    short          Pad;\n";
  OS << "    unsigned char  Format[ TYPE_FORMAT_STRING_SIZE ];\n";
  OS << "} " << CStem << "_MIDL_TYPE_FORMAT_STRING;\n\n";

  OS << "typedef struct _" << CStem << "_MIDL_PROC_FORMAT_STRING\n{\n";
  OS << "    short          Pad;\n";
  OS << "    unsigned char  Format[ PROC_FORMAT_STRING_SIZE ];\n";
  OS << "} " << CStem << "_MIDL_PROC_FORMAT_STRING;\n\n";

  if (IncludeExpr) {
    OS << "typedef struct _" << CStem << "_MIDL_EXPR_FORMAT_STRING\n{\n";
    OS << "    long           Pad;\n";
    OS << "    unsigned char  Format[ EXPR_FORMAT_STRING_SIZE ];\n";
    OS << "} " << CStem << "_MIDL_EXPR_FORMAT_STRING;\n\n";
  }

  if (UseNdr64)
    emitTransferSyntaxes(OS, /*WithNdr64=*/true);

  OS << "extern const " << CStem << "_MIDL_TYPE_FORMAT_STRING " << CStem
     << "__MIDL_TypeFormatString;\n";
  OS << "extern const " << CStem << "_MIDL_PROC_FORMAT_STRING " << CStem
     << "__MIDL_ProcFormatString;\n";
  if (IncludeExpr)
    OS << "extern const " << CStem << "_MIDL_EXPR_FORMAT_STRING " << CStem
       << "__MIDL_ExprFormatString;\n";
  if (IncludeRundown && !Aux.RundownTypes.empty())
    OS << "extern const NDR_RUNDOWN RundownRoutines[];\n";
  if (!Aux.ExprEvals.empty())
    OS << "extern const EXPR_EVAL ExprEvalRoutines[];\n";
  if (!Aux.UserMarshalTypes.empty()) {
    OS << "extern const USER_MARSHAL_ROUTINE_QUADRUPLE UserMarshalRoutines["
       << Aux.UserMarshalTypes.size() << "];\n";
    if (UseNdr64)
      OS << "extern const USER_MARSHAL_ROUTINE_QUADRUPLE "
            "NDR64_UserMarshalRoutines["
         << Aux.UserMarshalTypes.size() << "];\n";
  }
  OS << "\n";
}

static void emitSyntaxInfo(raw_ostream &OS, StringRef Name, StringRef CStem,
                           StringRef OffsetTableExpr,
                           StringRef Ndr64ProcTableExpr,
                           StringRef Ndr20DispExpr, StringRef Ndr64DispExpr,
                           bool HasUserMarshal) {
  OS << "static const MIDL_SYNTAX_INFO " << Name << "_SyntaxInfo[2] =\n{\n";
  OS << "    {\n";
  OS << "    " << kNdr20SyntaxInit << ",\n";
  OS << "    " << Ndr20DispExpr << ",\n";
  OS << "    " << CStem << "__MIDL_ProcFormatString.Format,\n";
  OS << "    " << OffsetTableExpr << ",\n";
  OS << "    " << CStem << "__MIDL_TypeFormatString.Format,\n";
  OS << "    " << (HasUserMarshal ? "UserMarshalRoutines" : "0") << ",\n";
  OS << "    0,\n    0\n    },\n";
  OS << "    {\n";
  OS << "    " << kNdr64SyntaxInit << ",\n";
  OS << "    " << Ndr64DispExpr << ",\n";
  OS << "    0,\n";
  OS << "    (unsigned short *) " << Ndr64ProcTableExpr << ",\n";
  OS << "    0,\n";
  OS << "    " << (HasUserMarshal ? "NDR64_UserMarshalRoutines" : "0") << ",\n";
  OS << "    0,\n    0\n    }\n};\n\n";
}

static void emitFormatStringDefs(raw_ostream &OS, StringRef CStem,
                                 const NdrFormatBuilder &Ndr,
                                 bool IncludeExpr) {
  OS << "static const " << CStem << "_MIDL_PROC_FORMAT_STRING " << CStem
     << "__MIDL_ProcFormatString =\n{\n    0,\n    {\n";
  emitByteArray(OS, Ndr.ProcFmt);
  OS << "    }\n};\n\n";

  OS << "static const " << CStem << "_MIDL_TYPE_FORMAT_STRING " << CStem
     << "__MIDL_TypeFormatString =\n{\n    0,\n    {\n";
  emitByteArray(OS, Ndr.TypeFmt);
  OS << "    }\n};\n\n";

  if (IncludeExpr) {
    OS << "static const " << CStem << "_MIDL_EXPR_FORMAT_STRING " << CStem
       << "__MIDL_ExprFormatString =\n{\n    0,\n    { 0x00 }\n};\n\n";
  }
}

static void emitRpcParamList(raw_ostream &OS, const MethodDecl &M) {
  if (M.Params.empty()) {
    OS << "void";
    return;
  }
  for (size_t I = 0; I < M.Params.size(); ++I) {
    if (I > 0)
      OS << ", ";
    const auto &P = M.Params[I];
    OS << P.Type.toCType() << " " << P.Name;
    for (const auto &D : P.Type.ArrayDims)
      OS << "[" << D << "]";
  }
}

} // namespace

//===----------------------------------------------------------------------===//
// COM Proxy/Stub (_p.c) and dlldata.c
//===----------------------------------------------------------------------===//

std::string llvm::midl::emitProxyFile(const MIDLUnit &Unit,
                                      const MidlOptions &Opts,
                                      StringRef HeaderFilename,
                                      StringRef Stem) {
  std::string CStem = sanitizeCIdent(Stem);
  uint32_t PtrSize = getPointerSize(Opts.Env);
  StringRef ArchGuard = getArchGuardMacro(Opts.Env);
  bool UseNdr64 = isNdr64Enabled(Opts);

  // Collect all non-imported, non-forward, non-local, non-dispinterface
  // [object] interfaces.
  std::vector<const InterfaceDecl *> ProxyIfaces;
  auto collectItf = [&](const InterfaceDecl &Itf) {
    if (Itf.IsImported || Itf.IsForwardDecl || Itf.IsDispInterface ||
        !Itf.isObjectInterface())
      return;
    if (Itf.Attrs.has("local"))
      return;
    ProxyIfaces.push_back(&Itf);
  };
  for (const auto &I : Unit.Interfaces)
    collectItf(I);
  for (const auto &L : Unit.Libraries)
    for (const auto &I : L.Interfaces)
      collectItf(I);

  NdrTypeIndex TI(Unit, PtrSize, Opts.PackAlign);
  StubAuxTables Aux;
  NdrFormatBuilder Ndr(TI, Aux, Opts.Robust);
  std::optional<Ndr64FormatBuilder> Ndr64;
  if (UseNdr64)
    Ndr64.emplace(TI, Aux);

  struct IfaceNdrInfo {
    const InterfaceDecl *Itf;
    uint32_t BaseSlots;
    uint32_t TotalSlots;
    std::string DelegatedBaseIID; // empty if inherits directly from IUnknown
    // Slots [3 .. TotalSlots-1] ONLY! Index 0 corresponds to vtable slot 3.
    std::vector<uint16_t> FormatOffsets;
    std::vector<uint32_t> Ndr64FragIds; // 0 => (FormatInfoRef)(LONG_PTR)-1
    std::vector<const MethodDecl *> VtblMethods;
  };
  std::vector<IfaceNdrInfo> Infos;

  for (const InterfaceDecl *Itf : ProxyIfaces) {
    StringRef Base = Itf->BaseName.empty() ? StringRef("IUnknown")
                                           : StringRef(Itf->BaseName);
    uint32_t BaseSlots = computeBaseInterfaceSlots(Unit, Base).first;
    std::vector<const MethodDecl *> VtblMethods;
    for (const auto &M : Itf->Methods)
      if (!M.Attrs.has("call_as"))
        VtblMethods.push_back(&M);

    IfaceNdrInfo Info{Itf,
                      BaseSlots,
                      BaseSlots + static_cast<uint32_t>(VtblMethods.size()),
                      (Base != "IUnknown") ? Base.str() : "",
                      {},
                      {},
                      VtblMethods};

    // Slots [3 .. BaseSlots-1] are delegated to BaseIID (-1).
    for (uint32_t S = 3; S < BaseSlots; ++S) {
      Info.FormatOffsets.push_back(0xFFFFu);
      Info.Ndr64FragIds.push_back(0);
    }
    for (uint32_t MIdx = 0; MIdx < VtblMethods.size(); ++MIdx) {
      const MethodDecl *M = VtblMethods[MIdx];
      const MethodDecl *RemoteM = M;
      if (M->Attrs.has("local")) {
        RemoteM = nullptr;
        for (const auto &Cand : Itf->Methods) {
          if (auto Target = Cand.Attrs.getFirstArg("call_as")) {
            if (*Target == M->Name) {
              RemoteM = &Cand;
              break;
            }
          }
        }
      }
      if (!RemoteM) {
        Info.FormatOffsets.push_back(0xFFFFu);
        Info.Ndr64FragIds.push_back(0);
      } else {
        uint16_t Off = Ndr.addProc(static_cast<uint16_t>(BaseSlots + MIdx),
                                   *RemoteM, *Itf, /*IsObject=*/true);
        Info.FormatOffsets.push_back(Off);
        if (UseNdr64)
          Info.Ndr64FragIds.push_back(
              Ndr64->addProc(*RemoteM, *Itf, /*IsObject=*/true));
      }
    }
    Infos.push_back(std::move(Info));
  }
  Ndr.finalize();

  std::string Buf;
  raw_string_ostream OS(Buf);

  OS << "/* this ALWAYS GENERATED file contains the proxy stub code */\n";
  OS << "/* File created by llvm-midl */\n\n";
  OS << "#if defined(" << ArchGuard << ")\n\n";
  OS << "#pragma warning( disable: 4049 )\n";
  OS << "#pragma warning( disable: 4211 )\n";
  OS << "#pragma warning( disable: 4232 )\n";
  OS << "#pragma warning( disable: 4024 )\n";
  OS << "#pragma warning( disable: 4152 )\n\n";
  OS << "#define USE_STUBLESS_PROXY\n\n";
  OS << "#ifndef __REQUIRED_RPCPROXY_H_VERSION__\n";
  OS << "#define __REQUIRED_RPCPROXY_H_VERSION__ 475\n";
  OS << "#endif\n\n";
  OS << "#include \"rpcproxy.h\"\n";
  OS << "#include \"" << HeaderFilename << "\"\n\n";

  emitFormatStringStructs(OS, CStem, Ndr, Aux, UseNdr64, /*IncludeExpr=*/true,
                          /*IncludeRundown=*/false);
  OS << "extern const MIDL_STUB_DESC Object_StubDesc;\n\n";

  if (UseNdr64)
    Ndr64->emitFragments(OS);

  // Per-interface proxy/stub descriptors.
  for (const auto &Info : Infos) {
    StringRef Name = Info.Itf->Name;
    bool IsDelegated = !Info.DelegatedBaseIID.empty();

    OS << "static const unsigned short " << Name
       << "_FormatStringOffsetTable[] =\n{\n";
    if (Info.FormatOffsets.empty()) {
      OS << "    0\n";
    } else {
      for (size_t I = 0; I < Info.FormatOffsets.size(); ++I) {
        OS << "    ";
        if (Info.FormatOffsets[I] == 0xFFFFu)
          OS << "(unsigned short) -1";
        else
          OS << Info.FormatOffsets[I];
        if (I + 1 < Info.FormatOffsets.size())
          OS << ",";
        OS << "\n";
      }
    }
    OS << "};\n\n";

    if (UseNdr64) {
      OS << "static const FormatInfoRef " << Name
         << "_Ndr64ProcTable[] =\n{\n";
      if (Info.Ndr64FragIds.empty()) {
        OS << "    0\n";
      } else {
        for (size_t I = 0; I < Info.Ndr64FragIds.size(); ++I) {
          OS << "    ";
          if (Info.Ndr64FragIds[I] == 0)
            OS << "(FormatInfoRef)(LONG_PTR) -1";
          else
            OS << "&__midl_frag" << Info.Ndr64FragIds[I];
          if (I + 1 < Info.Ndr64FragIds.size())
            OS << ",";
          OS << "\n";
        }
      }
      OS << "};\n\n";

      emitSyntaxInfo(OS, Name, CStem,
                     ("&" + Name + "_FormatStringOffsetTable[-3]").str(),
                     ("&" + Name + "_Ndr64ProcTable[-3]").str(), "0", "0",
                     !Aux.UserMarshalTypes.empty());

      OS << "static const MIDL_STUBLESS_PROXY_INFO " << Name
         << "_ProxyInfo =\n{\n";
      OS << "    &Object_StubDesc,\n";
      OS << "    " << CStem << "__MIDL_ProcFormatString.Format,\n";
      OS << "    &" << Name << "_FormatStringOffsetTable[-3],\n";
      OS << "    (RPC_SYNTAX_IDENTIFIER*)&_RpcTransferSyntax_2_0,\n";
      OS << "    2,\n";
      OS << "    (MIDL_SYNTAX_INFO*)" << Name << "_SyntaxInfo\n};\n\n";

      OS << "static const MIDL_SERVER_INFO " << Name << "_ServerInfo =\n{\n";
      OS << "    &Object_StubDesc,\n";
      OS << "    0,\n";
      OS << "    " << CStem << "__MIDL_ProcFormatString.Format,\n";
      OS << "    (unsigned short *) &" << Name
         << "_FormatStringOffsetTable[-3],\n";
      OS << "    0,\n";
      OS << "    (RPC_SYNTAX_IDENTIFIER*)&_NDR64_RpcTransferSyntax_1_0,\n";
      OS << "    2,\n";
      OS << "    (MIDL_SYNTAX_INFO*)" << Name << "_SyntaxInfo\n};\n\n";
    } else {
      OS << "static const MIDL_STUBLESS_PROXY_INFO " << Name
         << "_ProxyInfo =\n{\n";
      OS << "    &Object_StubDesc,\n";
      OS << "    " << CStem << "__MIDL_ProcFormatString.Format,\n";
      OS << "    &" << Name << "_FormatStringOffsetTable[-3],\n";
      OS << "    0,\n    0,\n    0\n};\n\n";

      OS << "static const MIDL_SERVER_INFO " << Name << "_ServerInfo =\n{\n";
      OS << "    &Object_StubDesc,\n";
      OS << "    0,\n";
      OS << "    " << CStem << "__MIDL_ProcFormatString.Format,\n";
      OS << "    &" << Name << "_FormatStringOffsetTable[-3],\n";
      OS << "    0,\n    0,\n    0,\n    0\n};\n\n";
    }

    OS << "CINTERFACE_PROXY_VTABLE(" << Info.TotalSlots << ") _" << Name
       << "ProxyVtbl =\n{\n";
    OS << "    &" << Name << "_ProxyInfo,\n";
    OS << "    &IID_" << Name << ",\n";
    OS << "    IUnknown_QueryInterface_Proxy,\n";
    OS << "    IUnknown_AddRef_Proxy,\n";
    OS << "    IUnknown_Release_Proxy";
    for (uint32_t S = 3; S < Info.TotalSlots; ++S) {
      OS << ",\n    ";
      if (S < Info.BaseSlots)
        OS << "0 /* delegated */";
      else if (Info.FormatOffsets[S - 3] == 0xFFFFu)
        OS << "0 /* local: " << Name << "::"
           << Info.VtblMethods[S - Info.BaseSlots]->getEffectiveName() << " */";
      else
        OS << "(void *) (INT_PTR) -1 /* " << Name << "::"
           << Info.VtblMethods[S - Info.BaseSlots]->getEffectiveName() << " */";
    }
    OS << "\n};\n\n";

    OS << "CInterfaceStubVtbl _" << Name << "StubVtbl =\n{\n";
    OS << "    &IID_" << Name << ",\n";
    OS << "    &" << Name << "_ServerInfo,\n";
    OS << "    " << Info.TotalSlots << ",\n";
    OS << "    0, /* pure interpreted */\n";
    OS << "    "
       << (IsDelegated ? "CStdStubBuffer_DELEGATING_METHODS"
                       : "CStdStubBuffer_METHODS")
       << "\n};\n\n";
  }

  emitExprEvalTable(OS, Aux.ExprEvals);
  emitUserMarshalTable(OS, Aux.UserMarshalTypes, /*IsNdr64=*/false);
  if (UseNdr64)
    emitUserMarshalTable(OS, Aux.UserMarshalTypes, /*IsNdr64=*/true);

  OS << "static const MIDL_STUB_DESC Object_StubDesc =\n{\n";
  OS << "    0,\n";
  OS << "    NdrOleAllocate,\n";
  OS << "    NdrOleFree,\n";
  OS << "    0,\n    0,\n    0,\n";
  OS << "    " << (Aux.ExprEvals.empty() ? "0" : "ExprEvalRoutines") << ",\n";
  OS << "    0,\n";
  OS << "    " << CStem << "__MIDL_TypeFormatString.Format,\n";
  OS << "    1, /* -error bounds_check flag */\n";
  OS << "    " << (UseNdr64 ? "0x60000" : "0x50002")
     << ", /* Ndr library version */\n";
  OS << "    0,\n    0x8010274, /* MIDL Version */\n";
  OS << "    0,\n";
  OS << "    " << (Aux.UserMarshalTypes.empty() ? "0" : "UserMarshalRoutines")
     << ",\n";
  OS << "    0, /* notify & notify_flag routine table */\n";
  OS << "    " << (UseNdr64 ? "0x2000001" : "0x1") << ", /* MIDL flag */\n";
  OS << "    0, /* cs routines */\n";
  OS << "    0, /* proxy/server info */\n";
  OS << "    0\n};\n\n";

  // Format string tables
  emitFormatStringDefs(OS, CStem, Ndr, /*IncludeExpr=*/true);

  // ProxyFileInfo tables
  OS << "const CInterfaceProxyVtbl * const _" << CStem
     << "_ProxyVtblList[] =\n{\n";
  for (const auto &Info : Infos)
    OS << "    ( CInterfaceProxyVtbl *) &_" << Info.Itf->Name << "ProxyVtbl,\n";
  OS << "    0\n};\n\n";

  OS << "const CInterfaceStubVtbl * const _" << CStem
     << "_StubVtblList[] =\n{\n";
  for (const auto &Info : Infos)
    OS << "    ( CInterfaceStubVtbl *) &_" << Info.Itf->Name << "StubVtbl,\n";
  OS << "    0\n};\n\n";

  OS << "PCInterfaceName const _" << CStem << "_InterfaceNamesList[] =\n{\n";
  for (const auto &Info : Infos)
    OS << "    \"" << Info.Itf->Name << "\",\n";
  OS << "    0\n};\n\n";

  OS << "const IID * const _" << CStem << "_BaseIIDList[] =\n{\n";
  for (const auto &Info : Infos) {
    if (!Info.DelegatedBaseIID.empty())
      OS << "    &IID_" << Info.DelegatedBaseIID << ",\n";
    else
      OS << "    0,\n";
  }
  OS << "    0\n};\n\n";

  OS << "#define _" << CStem << "_CHECK_IID(n) IID_GENERIC_CHECK_IID( _"
     << CStem << ", pIID, n )\n\n";
  OS << "int __stdcall _" << CStem
     << "_IID_Lookup( const IID * pIID, int * pIndex )\n{\n";
  if (Infos.empty()) {
    OS << "    (void)pIID;\n    (void)pIndex;\n    return 0;\n";
  } else {
    OS << "    int i;\n";
    OS << "    for ( i = 0; i < " << Infos.size() << "; ++i )\n    {\n";
    OS << "        if ( _" << CStem << "_CHECK_IID( i ) == 0 )\n        {\n";
    OS << "            *pIndex = i;\n";
    OS << "            return 1;\n        }\n    }\n";
    OS << "    return 0;\n";
  }
  OS << "}\n\n";

  OS << "EXTERN_C const ExtendedProxyFileInfo " << CStem
     << "_ProxyFileInfo =\n{\n";
  OS << "    (PCInterfaceProxyVtblList *) & _" << CStem
     << "_ProxyVtblList,\n";
  OS << "    (PCInterfaceStubVtblList *) & _" << CStem << "_StubVtblList,\n";
  OS << "    (const PCInterfaceName * ) & _" << CStem
     << "_InterfaceNamesList,\n";
  OS << "    (const IID ** ) & _" << CStem << "_BaseIIDList,\n";
  OS << "    & _" << CStem << "_IID_Lookup,\n";
  OS << "    " << Infos.size() << ",\n";
  OS << "    2,\n";
  OS << "    0, /* table of [async_uuid] interfaces */\n";
  OS << "    0,\n    0,\n    0\n};\n\n";

  OS << "#endif /* defined(" << ArchGuard << ") */\n";
  return Buf;
}

std::string llvm::midl::emitDllDataFile(const MIDLUnit &Unit, StringRef Stem) {
  (void)Unit;
  std::string CStem = sanitizeCIdent(Stem);
  std::string Buf;
  raw_string_ostream OS(Buf);

  OS << "/*********************************************************\n";
  OS << "   DllData file -- generated by llvm-midl\n";
  OS << "*********************************************************/\n\n";
  OS << "#define PROXY_DELEGATION\n\n";
  OS << "#include <rpcproxy.h>\n\n";
  OS << "#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n";
  OS << "EXTERN_PROXY_FILE( " << CStem << " )\n\n";
  OS << "PROXYFILE_LIST_START\n";
  OS << "  REFERENCE_PROXY_FILE( " << CStem << " ),\n";
  OS << "PROXYFILE_LIST_END\n\n";
  OS << "DLLDATA_ROUTINES( aProxyFileList, GET_DLL_CLSID )\n\n";
  OS << "#ifdef __cplusplus\n}\n#endif\n";
  return Buf;
}

//===----------------------------------------------------------------------===//
// Classic DCE/RPC Client (_c.c) & Server (_s.c) Stubs
//===----------------------------------------------------------------------===//

std::string llvm::midl::emitRpcClientStub(const MIDLUnit &Unit,
                                          const MidlOptions &Opts,
                                          StringRef HeaderFilename,
                                          StringRef Stem) {
  std::string CStem = sanitizeCIdent(Stem);
  uint32_t PtrSize = getPointerSize(Opts.Env);
  StringRef ArchGuard = getArchGuardMacro(Opts.Env);
  bool UseNdr64 = isNdr64Enabled(Opts);

  NdrTypeIndex TI(Unit, PtrSize, Opts.PackAlign);
  StubAuxTables Aux;
  NdrFormatBuilder Ndr(TI, Aux, Opts.Robust);
  std::optional<Ndr64FormatBuilder> Ndr64;
  if (UseNdr64)
    Ndr64.emplace(TI, Aux);

  struct RpcIfaceData {
    const InterfaceDecl *Itf;
    std::vector<uint16_t> ProcOffsets;
    std::vector<uint32_t> Ndr64FragIds;
    std::vector<CommFaultEntry> CommFaults;
    bool AnyCommFault = false;
  };
  std::vector<RpcIfaceData> RpcIfaces;
  for (const auto &Itf : Unit.Interfaces) {
    if (Itf.IsImported || Itf.IsForwardDecl || Itf.isObjectInterface())
      continue;
    RpcIfaceData D{&Itf, {}, {}, {}, false};
    for (uint32_t M = 0; M < Itf.Methods.size(); ++M) {
      CommFaultEntry CF;
      D.ProcOffsets.push_back(Ndr.addProc(static_cast<uint16_t>(M),
                                          Itf.Methods[M], Itf,
                                          /*IsObject=*/false, &CF));
      if (CF.CommOff != -2 || CF.FaultOff != -2)
        D.AnyCommFault = true;
      D.CommFaults.push_back(CF);
      if (UseNdr64)
        D.Ndr64FragIds.push_back(
            Ndr64->addProc(Itf.Methods[M], Itf, /*IsObject=*/false));
    }
    RpcIfaces.push_back(std::move(D));
  }
  Ndr.finalize();

  std::string Buf;
  raw_string_ostream OS(Buf);

  OS << "/* this ALWAYS GENERATED file contains the RPC client stubs */\n";
  OS << "/* File created by llvm-midl */\n\n";
  OS << "#if defined(" << ArchGuard << ")\n\n";
  OS << "#pragma warning( disable: 4049 )\n";
  OS << "#pragma warning( disable: 4211 )\n";
  OS << "#pragma warning( disable: 4024 )\n";
  OS << "#include <string.h>\n";
  OS << "#include \"" << HeaderFilename << "\"\n\n";

  emitFormatStringStructs(OS, CStem, Ndr, Aux, UseNdr64, /*IncludeExpr=*/false,
                          /*IncludeRundown=*/false);

  if (UseNdr64)
    Ndr64->emitFragments(OS);

  emitExprEvalTable(OS, Aux.ExprEvals);
  emitUserMarshalTable(OS, Aux.UserMarshalTypes, /*IsNdr64=*/false);
  if (UseNdr64)
    emitUserMarshalTable(OS, Aux.UserMarshalTypes, /*IsNdr64=*/true);

  for (const auto &D : RpcIfaces) {
    const auto &Itf = *D.Itf;
    Guid G = Itf.Attrs.getUuid().value_or(Guid{});
    auto [Maj, Min] = Itf.Attrs.getVersion();

    if (UseNdr64)
      OS << "extern const MIDL_STUBLESS_PROXY_INFO " << Itf.Name
         << "_ProxyInfo;\n\n";

    OS << "static const RPC_CLIENT_INTERFACE " << Itf.Name
       << "___RpcClientInterface =\n{\n";
    OS << "    sizeof(RPC_CLIENT_INTERFACE),\n";
    OS << "    {" << G.formatCInit(/*Upper=*/false, /*Spaces=*/false) << ",{"
       << Maj << "," << Min << "}},\n";
    OS << "    " << kNdr20SyntaxInit << ",\n";
    OS << "    0,\n    0,\n    0,\n    0,\n";
    if (UseNdr64) {
      OS << "    &" << Itf.Name << "_ProxyInfo,\n";
      OS << "    0x02000000\n};\n";
    } else {
      OS << "    0,\n    0x00000000\n};\n";
    }
    OS << "RPC_IF_HANDLE " << Itf.Name << "_v" << Maj << "_" << Min
       << "_c_ifspec = (RPC_IF_HANDLE)& " << Itf.Name
       << "___RpcClientInterface;\n\n";
    OS << "extern const MIDL_STUB_DESC " << Itf.Name << "_StubDesc;\n\n";

    std::string HandleFieldExpr = "0";
    if (Itf.HandleKind == RpcHandleKind::Implicit &&
        !Itf.ImplicitHandleName.empty()) {
      HandleFieldExpr = "&" + Itf.ImplicitHandleName;
    }

    for (size_t MIdx = 0; MIdx < Itf.Methods.size(); ++MIdx) {
      const auto &M = Itf.Methods[MIdx];
      bool IsVoid = M.ReturnType.BaseName == "void";
      OS << M.ReturnType.toCType() << " " << M.Name << "(";
      emitRpcParamList(OS, M);
      OS << ")\n{\n";
      if (!IsVoid)
        OS << "    CLIENT_CALL_RETURN _RetVal;\n    _RetVal = ";
      else
        OS << "    ";
      if (UseNdr64) {
        OS << "NdrClientCall3(\n";
        OS << "        ( PMIDL_STUBLESS_PROXY_INFO )&" << Itf.Name
           << "_ProxyInfo,\n";
        OS << "        " << MIdx << ",\n";
        OS << "        0";
      } else {
        OS << "NdrClientCall2(\n";
        OS << "        ( PMIDL_STUB_DESC )&" << Itf.Name << "_StubDesc,\n";
        OS << "        ( PFORMAT_STRING )&" << CStem
           << "__MIDL_ProcFormatString.Format[" << D.ProcOffsets[MIdx] << "]";
      }
      for (const auto &P : M.Params)
        OS << ",\n        " << P.Name;
      OS << ");\n";
      if (!IsVoid)
        OS << "    return ( " << M.ReturnType.toCType()
           << " )_RetVal.Simple;\n";
      OS << "}\n\n";
    }

    if (D.AnyCommFault) {
      OS << "static const COMM_FAULT_OFFSETS " << Itf.Name
         << "_CommFaultOffsets[] =\n{\n";
      for (size_t I = 0; I < D.CommFaults.size(); ++I) {
        OS << "    { " << D.CommFaults[I].CommOff << ", "
           << D.CommFaults[I].FaultOff << " }"
           << (I + 1 < D.CommFaults.size() ? "," : "") << "\n";
      }
      OS << "};\n\n";
    }

    if (UseNdr64) {
      OS << "static const unsigned short " << Itf.Name
         << "_FormatStringOffsetTable[] =\n{\n";
      for (size_t I = 0; I < D.ProcOffsets.size(); ++I)
        OS << "    " << D.ProcOffsets[I]
           << (I + 1 < D.ProcOffsets.size() ? "," : "") << "\n";
      if (D.ProcOffsets.empty())
        OS << "    0\n";
      OS << "};\n\n";

      OS << "static const FormatInfoRef " << Itf.Name
         << "_Ndr64ProcTable[] =\n{\n";
      for (size_t I = 0; I < D.Ndr64FragIds.size(); ++I)
        OS << "    &__midl_frag" << D.Ndr64FragIds[I]
           << (I + 1 < D.Ndr64FragIds.size() ? "," : "") << "\n";
      if (D.Ndr64FragIds.empty())
        OS << "    0\n";
      OS << "};\n\n";

      emitSyntaxInfo(OS, Itf.Name, CStem,
                     Itf.Name + "_FormatStringOffsetTable",
                     Itf.Name + "_Ndr64ProcTable", "0", "0",
                     !Aux.UserMarshalTypes.empty());

      OS << "static const MIDL_STUBLESS_PROXY_INFO " << Itf.Name
         << "_ProxyInfo =\n{\n";
      OS << "    &" << Itf.Name << "_StubDesc,\n";
      OS << "    " << CStem << "__MIDL_ProcFormatString.Format,\n";
      OS << "    " << Itf.Name << "_FormatStringOffsetTable,\n";
      OS << "    (RPC_SYNTAX_IDENTIFIER*)&_RpcTransferSyntax_2_0,\n";
      OS << "    2,\n";
      OS << "    (MIDL_SYNTAX_INFO*)" << Itf.Name << "_SyntaxInfo\n};\n\n";
    }

    OS << "static const MIDL_STUB_DESC " << Itf.Name << "_StubDesc =\n{\n";
    OS << "    (void *)& " << Itf.Name << "___RpcClientInterface,\n";
    OS << "    MIDL_user_allocate,\n";
    OS << "    MIDL_user_free,\n";
    OS << "    " << HandleFieldExpr << ",\n";
    OS << "    0,\n    0,\n";
    OS << "    " << (Aux.ExprEvals.empty() ? "0" : "ExprEvalRoutines") << ",\n";
    OS << "    0,\n";
    OS << "    " << CStem << "__MIDL_TypeFormatString.Format,\n";
    OS << "    1,\n";
    OS << "    " << (UseNdr64 ? "0x60000" : "0x50002") << ",\n";
    OS << "    0,\n    0x8010274,\n";
    OS << "    "
       << (D.AnyCommFault ? (Itf.Name + "_CommFaultOffsets") : "0") << ",\n";
    OS << "    "
       << (Aux.UserMarshalTypes.empty() ? "0" : "UserMarshalRoutines") << ",\n";
    OS << "    0,\n";
    OS << "    " << (UseNdr64 ? "0x2000001" : "0x1") << ",\n";
    OS << "    0,\n";
    OS << "    "
       << (UseNdr64 ? ("(void *)& " + Itf.Name + "_ProxyInfo") : "0") << ",\n";
    OS << "    0\n};\n\n";
  }

  emitFormatStringDefs(OS, CStem, Ndr, /*IncludeExpr=*/false);

  OS << "#endif /* defined(" << ArchGuard << ") */\n";
  return Buf;
}

std::string llvm::midl::emitRpcServerStub(const MIDLUnit &Unit,
                                          const MidlOptions &Opts,
                                          StringRef HeaderFilename,
                                          StringRef Stem) {
  std::string CStem = sanitizeCIdent(Stem);
  uint32_t PtrSize = getPointerSize(Opts.Env);
  StringRef ArchGuard = getArchGuardMacro(Opts.Env);
  bool UseNdr64 = isNdr64Enabled(Opts);

  NdrTypeIndex TI(Unit, PtrSize, Opts.PackAlign);
  StubAuxTables Aux;
  NdrFormatBuilder Ndr(TI, Aux, Opts.Robust);
  std::optional<Ndr64FormatBuilder> Ndr64;
  if (UseNdr64)
    Ndr64.emplace(TI, Aux);

  struct RpcIfaceData {
    const InterfaceDecl *Itf;
    std::vector<uint16_t> ProcOffsets;
    std::vector<uint32_t> Ndr64FragIds;
  };
  std::vector<RpcIfaceData> RpcIfaces;
  for (const auto &Itf : Unit.Interfaces) {
    if (Itf.IsImported || Itf.IsForwardDecl || Itf.isObjectInterface())
      continue;
    RpcIfaceData D{&Itf, {}, {}};
    for (uint32_t M = 0; M < Itf.Methods.size(); ++M) {
      D.ProcOffsets.push_back(Ndr.addProc(static_cast<uint16_t>(M),
                                          Itf.Methods[M], Itf,
                                          /*IsObject=*/false));
      if (UseNdr64)
        D.Ndr64FragIds.push_back(
            Ndr64->addProc(Itf.Methods[M], Itf, /*IsObject=*/false));
    }
    RpcIfaces.push_back(std::move(D));
  }
  Ndr.finalize();

  std::string Buf;
  raw_string_ostream OS(Buf);

  OS << "/* this ALWAYS GENERATED file contains the RPC server stubs */\n";
  OS << "/* File created by llvm-midl */\n\n";
  OS << "#if defined(" << ArchGuard << ")\n\n";
  OS << "#pragma warning( disable: 4049 )\n";
  OS << "#pragma warning( disable: 4211 )\n";
  OS << "#pragma warning( disable: 4024 )\n";
  OS << "#include <string.h>\n";
  OS << "#include \"" << HeaderFilename << "\"\n\n";

  emitFormatStringStructs(OS, CStem, Ndr, Aux, UseNdr64, /*IncludeExpr=*/false,
                          /*IncludeRundown=*/true);

  if (UseNdr64)
    Ndr64->emitFragments(OS);

  emitRundownTable(OS, Aux.RundownTypes);
  emitExprEvalTable(OS, Aux.ExprEvals);
  emitUserMarshalTable(OS, Aux.UserMarshalTypes, /*IsNdr64=*/false);
  if (UseNdr64)
    emitUserMarshalTable(OS, Aux.UserMarshalTypes, /*IsNdr64=*/true);

  for (const auto &D : RpcIfaces) {
    const auto &Itf = *D.Itf;
    Guid G = Itf.Attrs.getUuid().value_or(Guid{});
    auto [Maj, Min] = Itf.Attrs.getVersion();

    OS << "extern const MIDL_SERVER_INFO " << Itf.Name << "_ServerInfo;\n";
    OS << "extern const RPC_DISPATCH_TABLE " << Itf.Name << "_v" << Maj << "_"
       << Min << "_DispatchTable;\n\n";

    OS << "static const RPC_SERVER_INTERFACE " << Itf.Name
       << "___RpcServerInterface =\n{\n";
    OS << "    sizeof(RPC_SERVER_INTERFACE),\n";
    OS << "    {" << G.formatCInit(/*Upper=*/false, /*Spaces=*/false) << ",{"
       << Maj << "," << Min << "}},\n";
    OS << "    " << kNdr20SyntaxInit << ",\n";
    OS << "    (RPC_DISPATCH_TABLE*)&" << Itf.Name << "_v" << Maj << "_" << Min
       << "_DispatchTable,\n";
    OS << "    0,\n    0,\n    0,\n";
    OS << "    &" << Itf.Name << "_ServerInfo,\n";
    OS << "    " << (UseNdr64 ? "0x06000000" : "0x04000000") << "\n};\n";
    OS << "RPC_IF_HANDLE " << Itf.Name << "_v" << Maj << "_" << Min
       << "_s_ifspec = (RPC_IF_HANDLE)& " << Itf.Name
       << "___RpcServerInterface;\n\n";

    OS << "static const MIDL_STUB_DESC " << Itf.Name << "_StubDesc =\n{\n";
    OS << "    (void *)& " << Itf.Name << "___RpcServerInterface,\n";
    OS << "    MIDL_user_allocate,\n";
    OS << "    MIDL_user_free,\n";
    OS << "    0,\n";
    OS << "    " << (Aux.RundownTypes.empty() ? "0" : "RundownRoutines")
       << ",\n";
    OS << "    0,\n";
    OS << "    " << (Aux.ExprEvals.empty() ? "0" : "ExprEvalRoutines") << ",\n";
    OS << "    0,\n";
    OS << "    " << CStem << "__MIDL_TypeFormatString.Format,\n";
    OS << "    1,\n";
    OS << "    " << (UseNdr64 ? "0x60000" : "0x50002") << ",\n";
    OS << "    0,\n    0x8010274,\n    0,\n";
    OS << "    "
       << (Aux.UserMarshalTypes.empty() ? "0" : "UserMarshalRoutines") << ",\n";
    OS << "    0,\n";
    OS << "    " << (UseNdr64 ? "0x2000001" : "0x1") << ",\n";
    OS << "    0,\n";
    OS << "    "
       << (UseNdr64 ? ("(void *)& " + Itf.Name + "_ServerInfo") : "0")
       << ",\n";
    OS << "    0\n};\n\n";

    OS << "static const SERVER_ROUTINE " << Itf.Name
       << "_ServerRoutineTable[] =\n{\n";
    for (size_t I = 0; I < Itf.Methods.size(); ++I) {
      OS << "    (SERVER_ROUTINE)" << Itf.Methods[I].Name;
      if (I + 1 < Itf.Methods.size())
        OS << ",";
      OS << "\n";
    }
    if (Itf.Methods.empty())
      OS << "    0\n";
    OS << "};\n\n";

    OS << "static const unsigned short " << Itf.Name
       << "_FormatStringOffsetTable[] =\n{\n";
    for (size_t I = 0; I < D.ProcOffsets.size(); ++I) {
      OS << "    " << D.ProcOffsets[I];
      if (I + 1 < D.ProcOffsets.size())
        OS << ",";
      OS << "\n";
    }
    if (D.ProcOffsets.empty())
      OS << "    0\n";
    OS << "};\n\n";

    OS << "static const RPC_DISPATCH_FUNCTION " << Itf.Name << "_table[] =\n{\n";
    for (size_t I = 0; I < Itf.Methods.size(); ++I)
      OS << "    " << (UseNdr64 ? "NdrServerCallAll" : "NdrServerCall2")
         << ",\n";
    OS << "    0\n};\n\n";

    OS << "const RPC_DISPATCH_TABLE " << Itf.Name << "_v" << Maj << "_" << Min
       << "_DispatchTable =\n{\n";
    OS << "    " << Itf.Methods.size() << ",\n";
    OS << "    (RPC_DISPATCH_FUNCTION*)" << Itf.Name << "_table\n};\n\n";

    if (UseNdr64) {
      OS << "static const FormatInfoRef " << Itf.Name
         << "_Ndr64ProcTable[] =\n{\n";
      for (size_t I = 0; I < D.Ndr64FragIds.size(); ++I)
        OS << "    &__midl_frag" << D.Ndr64FragIds[I]
           << (I + 1 < D.Ndr64FragIds.size() ? "," : "") << "\n";
      if (D.Ndr64FragIds.empty())
        OS << "    0\n";
      OS << "};\n\n";

      OS << "static const RPC_DISPATCH_FUNCTION " << Itf.Name
         << "_NDR64__table[] =\n{\n";
      for (size_t I = 0; I < Itf.Methods.size(); ++I)
        OS << "    NdrServerCallAll,\n";
      OS << "    0\n};\n\n";

      OS << "static const RPC_DISPATCH_TABLE " << Itf.Name << "_NDR64__v"
         << Maj << "_" << Min << "_DispatchTable =\n{\n";
      OS << "    " << Itf.Methods.size() << ",\n";
      OS << "    (RPC_DISPATCH_FUNCTION*)" << Itf.Name << "_NDR64__table\n};\n\n";

      std::string Ndr20Disp = "(RPC_DISPATCH_TABLE*)&" + Itf.Name + "_v" +
                              std::to_string(Maj) + "_" + std::to_string(Min) +
                              "_DispatchTable";
      std::string Ndr64Disp = "(RPC_DISPATCH_TABLE*)&" + Itf.Name + "_NDR64__v" +
                              std::to_string(Maj) + "_" + std::to_string(Min) +
                              "_DispatchTable";
      emitSyntaxInfo(OS, Itf.Name, CStem,
                     Itf.Name + "_FormatStringOffsetTable",
                     Itf.Name + "_Ndr64ProcTable", Ndr20Disp, Ndr64Disp,
                     !Aux.UserMarshalTypes.empty());

      OS << "static const MIDL_SERVER_INFO " << Itf.Name
         << "_ServerInfo =\n{\n";
      OS << "    &" << Itf.Name << "_StubDesc,\n";
      OS << "    " << Itf.Name << "_ServerRoutineTable,\n";
      OS << "    " << CStem << "__MIDL_ProcFormatString.Format,\n";
      OS << "    (unsigned short *) " << Itf.Name
         << "_FormatStringOffsetTable,\n";
      OS << "    0,\n";
      OS << "    (RPC_SYNTAX_IDENTIFIER*)&_NDR64_RpcTransferSyntax_1_0,\n";
      OS << "    2,\n";
      OS << "    (MIDL_SYNTAX_INFO*)" << Itf.Name << "_SyntaxInfo\n};\n\n";
    } else {
      OS << "static const MIDL_SERVER_INFO " << Itf.Name
         << "_ServerInfo =\n{\n";
      OS << "    &" << Itf.Name << "_StubDesc,\n";
      OS << "    " << Itf.Name << "_ServerRoutineTable,\n";
      OS << "    " << CStem << "__MIDL_ProcFormatString.Format,\n";
      OS << "    " << Itf.Name << "_FormatStringOffsetTable,\n";
      OS << "    0,\n    0,\n    0,\n    0\n};\n\n";
    }
  }

  emitFormatStringDefs(OS, CStem, Ndr, /*IncludeExpr=*/false);

  OS << "#endif /* defined(" << ArchGuard << ") */\n";
  return Buf;
}
