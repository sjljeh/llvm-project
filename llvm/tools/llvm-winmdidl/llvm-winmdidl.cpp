//===- llvm-winmdidl.cpp - Windows Metadata (.winmd) to MIDL Decompiler ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Microsoft winmdidl.exe-compatible ECMA-335 Windows Metadata (.winmd) to
// MIDL 2.0 / WinRT IDL decompiler.
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Object/WinMD.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/OptTable.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Driver.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/StringSaver.h"
#include "llvm/Support/WindowsGUID.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace llvm;
using namespace llvm::opt;
using namespace llvm::object::winmd;
using namespace llvm::support::endian;

namespace {

enum ID {
  OPT_INVALID = 0,
#define OPTION(...) LLVM_MAKE_OPT_ID(__VA_ARGS__),
#include "Opts.inc"
#undef OPTION
};

#define OPTTABLE_CODE
#include "Opts.inc"

class WinmdidlOptTable : public opt::OptTable {
public:
  WinmdidlOptTable() : OptTable(optionTables(), /*IgnoreCase=*/true) {}
};

[[noreturn]] static void reportError(const Twine &Msg, int ExitCode = 1) {
  WithColor::error(errs(), "llvm-winmdidl") << Msg << '\n';
  exit(ExitCode);
}

static bool hasWinMDExtension(StringRef Path) {
  return sys::path::extension(Path).equals_insensitive(".winmd");
}

static void collectWinMDDirFiles(StringRef DirPath,
                                 std::vector<std::string> &Out) {
  if (!sys::fs::exists(DirPath))
    reportError("metadata directory does not exist: '" + DirPath + "'");
  if (!sys::fs::is_directory(DirPath)) {
    if (hasWinMDExtension(DirPath))
      Out.push_back(DirPath.str());
    return;
  }
  std::error_code EC;
  std::vector<std::string> Found;
  for (sys::fs::directory_iterator It(DirPath, EC), End; It != End && !EC;
       It.increment(EC)) {
    StringRef Entry = It->path();
    if (!sys::fs::is_directory(Entry) && hasWinMDExtension(Entry))
      Found.push_back(Entry.str());
  }
  if (EC)
    reportError("failed to scan metadata directory '" + DirPath +
                "': " + EC.message());
  std::sort(Found.begin(), Found.end());
  Out.insert(Out.end(), Found.begin(), Found.end());
}

static uint64_t makeParentKey(TableId Tbl, uint32_t Row1Based) {
  return (static_cast<uint64_t>(Tbl) << 32) | Row1Based;
}

static std::string makeFullName(StringRef NS, StringRef Name) {
  if (NS.empty())
    return Name.str();
  return (NS + "." + Name).str();
}

static StringRef stripGenericArity(StringRef Name) {
  size_t Tick = Name.find('`');
  return Tick == StringRef::npos ? Name : Name.slice(0, Tick);
}

static StringRef stripAssemblyQualification(StringRef TypeStr) {
  size_t Comma = TypeStr.find(',');
  if (Comma != StringRef::npos)
    TypeStr = TypeStr.slice(0, Comma);
  return TypeStr.trim();
}

static std::string escapeIDLString(StringRef S) {
  std::string Out;
  Out.reserve(S.size());
  for (char C : S) {
    switch (C) {
    case '\\':
      Out += "\\\\";
      break;
    case '"':
      Out += "\\\"";
      break;
    case '\n':
      Out += "\\n";
      break;
    case '\r':
      Out += "\\r";
      break;
    case '\t':
      Out += "\\t";
      break;
    default:
      Out.push_back(C);
      break;
    }
  }
  return Out;
}

static std::string formatHexVersion(uint32_t V) {
  std::string S;
  raw_string_ostream OS(S);
  OS << "0x" << format_hex_no_prefix(V, 8, /*Upper=*/true);
  return S;
}

static std::string formatContractVersion(uint32_t V) {
  uint32_t Maj = (V >> 16) & 0xFFFFu;
  uint32_t Min = V & 0xFFFFu;
  if (Maj == 0 && Min > 0) {
    Maj = Min;
    Min = 0;
  }
  return std::to_string(Maj) + "." + std::to_string(Min);
}

static bool isSystemBuiltInNamespace(StringRef NS) {
  return NS.empty() || NS == "System" || NS.starts_with("System.") ||
         NS == "Windows.Foundation.Metadata";
}

//===----------------------------------------------------------------------===//
// Metadata Indexing & Classification
//===----------------------------------------------------------------------===//

enum class WinRTTypeKind : uint8_t {
  ApiContract = 0,
  Enum = 1,
  Struct = 2,
  Delegate = 3,
  Interface = 4,
  RuntimeClass = 5,
  Unknown = 6,
};

struct MethodSemInfo {
  uint16_t Semantics = 0;
  std::string AssocName;
};

struct FileIndex {
  const WinMDFile &File;
  DenseMap<uint64_t, SmallVector<const CustomAttributeRow *, 4>> Attrs;
  DenseMap<uint32_t, const ConstantRow *> FieldConstants;
  DenseMap<uint32_t, MethodSemInfo> MethodSemantics;
  DenseMap<uint32_t, SmallVector<uint32_t, 4>> InterfaceImpls; // 1-based rows
  DenseMap<uint32_t, SmallVector<std::pair<uint16_t, std::string>, 2>>
      TypeGenericParams;
  DenseSet<uint32_t> NestedTypeDefs;

  explicit FileIndex(const WinMDFile &F) : File(F) { build(); }

  void build() {
    for (const auto &NC : File.Tables.NestedClasses)
      NestedTypeDefs.insert(NC.NestedClass);

    for (const auto &CA : File.Tables.CustomAttributes) {
      auto [Tbl, Row] =
          decodeCodedIndex(CodedIndexKind::HasCustomAttribute, CA.Parent);
      if (Tbl != TableId::NumTables && Row != 0)
        Attrs[makeParentKey(Tbl, Row)].push_back(&CA);
    }

    for (const auto &C : File.Tables.Constants) {
      auto [Tbl, Row] = decodeCodedIndex(CodedIndexKind::HasConstant, C.Parent);
      if (Tbl == TableId::Field && Row != 0)
        FieldConstants[Row] = &C;
    }

    for (const auto &MS : File.Tables.MethodSemantics) {
      auto [Tbl, Row] =
          decodeCodedIndex(CodedIndexKind::HasSemantics, MS.Association);
      if (Row == 0)
        continue;
      std::string AssocName;
      if (Tbl == TableId::Property && Row <= File.Tables.Properties.size())
        AssocName = File.getString(File.Tables.Properties[Row - 1].Name).str();
      else if (Tbl == TableId::Event && Row <= File.Tables.Events.size())
        AssocName = File.getString(File.Tables.Events[Row - 1].Name).str();
      MethodSemantics[MS.Method] = {MS.Semantics, std::move(AssocName)};
    }

    for (uint32_t I = 1; I <= File.Tables.InterfaceImpls.size(); ++I) {
      uint32_t Cls = File.Tables.InterfaceImpls[I - 1].Class;
      if (Cls != 0)
        InterfaceImpls[Cls].push_back(I);
    }

    for (const auto &GP : File.Tables.GenericParams) {
      auto [Tbl, Row] =
          decodeCodedIndex(CodedIndexKind::TypeOrMethodDef, GP.Owner);
      if (Tbl == TableId::TypeDef && Row != 0)
        TypeGenericParams[Row].push_back(
            {GP.Number, File.getString(GP.Name).str()});
    }
    for (auto &KV : TypeGenericParams) {
      std::sort(KV.second.begin(), KV.second.end(),
                [](const auto &A, const auto &B) { return A.first < B.first; });
    }
  }

  /// Resolve a TypeDefOrRef coded index to (Namespace, RawName) when it refers
  /// to a TypeDef or TypeRef. Returns false for TypeSpec or invalid.
  bool resolveSimpleTypeDefOrRef(uint32_t Coded, StringRef &NS,
                                 StringRef &Name) const {
    auto [ResolvedNS, ResolvedName] = File.resolveTypeDefOrRef(Coded);
    if (ResolvedNS.empty() && ResolvedName.empty())
      return false;
    NS = ResolvedNS;
    Name = ResolvedName;
    return true;
  }

  /// Resolve a CustomAttribute's constructor to (AttrNS, AttrName, CtorSig).
  bool resolveCustomAttrCtor(const CustomAttributeRow &CA, StringRef &AttrNS,
                             StringRef &AttrName,
                             ArrayRef<uint8_t> &CtorSig) const {
    auto Info = File.resolveCustomAttributeType(CA.Type);
    if (!Info)
      return false;
    AttrNS = Info->Namespace;
    AttrName = Info->Name;
    CtorSig = Info->SigBlob;
    return true;
  }

  bool hasAttribute(TableId ParentTbl, uint32_t ParentRow, StringRef TargetNS,
                    StringRef TargetName) const {
    auto It = Attrs.find(makeParentKey(ParentTbl, ParentRow));
    if (It == Attrs.end())
      return false;
    for (const CustomAttributeRow *CA : It->second) {
      StringRef ANS, AName;
      ArrayRef<uint8_t> Sig;
      if (resolveCustomAttrCtor(*CA, ANS, AName, Sig) && ANS == TargetNS &&
          AName == TargetName)
        return true;
    }
    return false;
  }

  WinRTTypeKind classifyTypeDef(uint32_t TDIdx) const {
    if (TDIdx == 0 || TDIdx > File.Tables.TypeDefs.size())
      return WinRTTypeKind::Unknown;
    const auto &TD = File.Tables.TypeDefs[TDIdx - 1];
    StringRef Name = File.getString(TD.TypeName);
    if (Name.empty() || Name == "<Module>" || Name.starts_with("<"))
      return WinRTTypeKind::Unknown;
    if (NestedTypeDefs.contains(TDIdx))
      return WinRTTypeKind::Unknown;
    uint32_t Vis = TD.Flags & 0x07u;
    if (Vis == tdNestedPrivate)
      return WinRTTypeKind::Unknown;

    if ((TD.Flags & tdInterface) != 0)
      return WinRTTypeKind::Interface;

    StringRef ExtNS, ExtName;
    if (resolveSimpleTypeDefOrRef(TD.Extends, ExtNS, ExtName)) {
      if (ExtNS == "System" && ExtName == "Attribute")
        return WinRTTypeKind::Unknown;
      if (ExtNS == "System" && ExtName == "Enum")
        return WinRTTypeKind::Enum;
      if (ExtNS == "System" &&
          (ExtName == "MulticastDelegate" || ExtName == "Delegate"))
        return WinRTTypeKind::Delegate;
      if (ExtNS == "System" && ExtName == "ValueType") {
        if (hasAttribute(TableId::TypeDef, TDIdx, "Windows.Foundation.Metadata",
                         "ApiContractAttribute"))
          return WinRTTypeKind::ApiContract;
        return WinRTTypeKind::Struct;
      }
    }
    return WinRTTypeKind::RuntimeClass;
  }
};

//===----------------------------------------------------------------------===//
// ECMA-335 Signature Decoder
//===----------------------------------------------------------------------===//

struct DecodedType {
  enum Kind : uint8_t {
    Void,
    Primitive,
    ValueType,
    RefType,
    GenericInst,
    GenericVar,
    SZArray,
    ByRef,
    Ptr,
  };

  Kind K = Void;
  std::string BaseName;  // Full MIDL name (no trailing *), e.g. "INT32", "Contoso.Foo"
  std::string Namespace; // Non-empty for ValueType/RefType/GenericInst
  std::string ShortName; // Un-backticked short name
  std::string RawName;   // Original metadata name (may include `N)
  bool IsValueType = false;
  bool IsObject = false;
  std::vector<DecodedType> GenericArgs;
  std::unique_ptr<DecodedType> Inner;

  bool containsGenericVar() const {
    if (K == GenericVar)
      return true;
    if (Inner && Inner->containsGenericVar())
      return true;
    for (const auto &Arg : GenericArgs)
      if (Arg.containsGenericVar())
        return true;
    return false;
  }

  /// Format as a WinRT ABI type (suitable for [in], struct field, generic arg).
  std::string formatAbi() const {
    switch (K) {
    case Void:
      return "void";
    case Primitive:
      return IsObject ? "IInspectable*" : BaseName;
    case ValueType:
      return BaseName;
    case RefType:
      return BaseName + "*";
    case GenericInst: {
      std::string S = formatGenericBaseAndArgs();
      if (!IsValueType)
        S.push_back('*');
      return S;
    }
    case GenericVar:
      return BaseName;
    case SZArray:
      return Inner ? (Inner->formatAbi() + "*") : "void*";
    case ByRef:
    case Ptr:
      return Inner ? (Inner->formatAbi() + "*") : "void*";
    }
    return "void";
  }

  /// Format generic instantiation without trailing '*' (for `declare`,
  /// `requires`, and `runtimeclass` implemented interfaces).
  std::string formatGenericBaseAndArgs() const {
    std::string S = BaseName;
    if (!GenericArgs.empty()) {
      S.push_back('<');
      for (size_t I = 0; I < GenericArgs.size(); ++I) {
        if (I > 0)
          S += ", ";
        S += GenericArgs[I].formatAbi();
      }
      S.push_back('>');
    }
    return S;
  }

  /// Format as interface/class reference name (no trailing '*').
  std::string formatTypeName() const {
    if (K == GenericInst)
      return formatGenericBaseAndArgs();
    return BaseName;
  }
};

struct SignatureDecoder {
  const FileIndex &Idx;
  const SmallVectorImpl<std::pair<uint16_t, std::string>> *GenericParams;

  SignatureDecoder(
      const FileIndex &Idx,
      const SmallVectorImpl<std::pair<uint16_t, std::string>> *GPs = nullptr)
      : Idx(Idx), GenericParams(GPs) {}

  void skipCustomMods(ArrayRef<uint8_t> Data, size_t &Pos) const {
    while (Pos < Data.size()) {
      uint8_t B = Data[Pos];
      if (B == ELEMENT_TYPE_CMOD_REQD || B == ELEMENT_TYPE_CMOD_OPT) {
        ++Pos;
        uint32_t Dummy = 0;
        decodeCompressedUInt(Data, Pos, Dummy);
      } else if (B == ELEMENT_TYPE_PINNED) {
        ++Pos;
      } else {
        break;
      }
    }
  }

  bool decodeType(ArrayRef<uint8_t> Data, size_t &Pos, DecodedType &Out) const {
    SmallDenseSet<uint32_t, 8> VisitingTypeSpecs;
    return decodeTypeImpl(Data, Pos, Out, VisitingTypeSpecs, /*Depth=*/0);
  }

  bool decodeTypeImpl(ArrayRef<uint8_t> Data, size_t &Pos, DecodedType &Out,
                      SmallDenseSet<uint32_t, 8> &VisitingTypeSpecs,
                      unsigned Depth) const {
    if (Depth > 64)
      return false;
    skipCustomMods(Data, Pos);
    if (Pos >= Data.size())
      return false;

    uint8_t ET = Data[Pos++];
    switch (ET) {
    case ELEMENT_TYPE_VOID:
      Out.K = DecodedType::Void;
      Out.BaseName = "void";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_BOOLEAN:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "boolean";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_CHAR:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "WCHAR";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_I1:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "INT8";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_U1:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "BYTE";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_I2:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "INT16";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_U2:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "UINT16";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_I4:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "INT32";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_U4:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "UINT32";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_I8:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "INT64";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_U8:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "UINT64";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_R4:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "FLOAT";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_R8:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "DOUBLE";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_STRING:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "HSTRING";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_OBJECT:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "IInspectable";
      Out.IsValueType = false;
      Out.IsObject = true;
      return true;
    case ELEMENT_TYPE_I:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "INT_PTR";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_U:
      Out.K = DecodedType::Primitive;
      Out.BaseName = "UINT_PTR";
      Out.IsValueType = true;
      return true;
    case ELEMENT_TYPE_VALUETYPE:
    case ELEMENT_TYPE_CLASS: {
      uint32_t TDR = 0;
      if (!decodeCompressedUInt(Data, Pos, TDR))
        return false;
      bool IsVal = (ET == ELEMENT_TYPE_VALUETYPE);
      StringRef NS, Name;
      if (Idx.resolveSimpleTypeDefOrRef(TDR, NS, Name)) {
        if (IsVal && NS == "System" && Name == "Guid") {
          Out.K = DecodedType::Primitive;
          Out.BaseName = "GUID";
          Out.IsValueType = true;
          return true;
        }
        if (IsVal && NS == "Windows.Foundation" &&
            Name == "EventRegistrationToken") {
          Out.K = DecodedType::Primitive;
          Out.BaseName = "EventRegistrationToken";
          Out.IsValueType = true;
          return true;
        }
        if (IsVal && NS == "Windows.Foundation" && Name == "AsyncStatus") {
          Out.K = DecodedType::Primitive;
          Out.BaseName = "AsyncStatus";
          Out.IsValueType = true;
          return true;
        }
        if (IsVal && NS == "Windows.Foundation" && Name == "HResult") {
          Out.K = DecodedType::Primitive;
          Out.BaseName = "HRESULT";
          Out.IsValueType = true;
          return true;
        }
        if (!IsVal && NS == "System" && Name == "Object") {
          Out.K = DecodedType::Primitive;
          Out.BaseName = "IInspectable";
          Out.IsValueType = false;
          Out.IsObject = true;
          return true;
        }
        Out.K = IsVal ? DecodedType::ValueType : DecodedType::RefType;
        Out.Namespace = NS.str();
        Out.RawName = Name.str();
        Out.ShortName = stripGenericArity(Name).str();
        Out.BaseName = makeFullName(NS, Out.ShortName);
        Out.IsValueType = IsVal;
        return true;
      }
      // Fallback: TypeSpec
      auto [Tbl, Row] = decodeCodedIndex(CodedIndexKind::TypeDefOrRef, TDR);
      if (Tbl == TableId::TypeSpec && Row >= 1 &&
          Row <= Idx.File.Tables.TypeSpecs.size()) {
        if (!VisitingTypeSpecs.insert(Row).second)
          return false;
        ArrayRef<uint8_t> TSSig =
            Idx.File.getBlob(Idx.File.Tables.TypeSpecs[Row - 1].Signature);
        size_t TSPos = 0;
        bool Ok = decodeTypeImpl(TSSig, TSPos, Out, VisitingTypeSpecs,
                                 Depth + 1);
        VisitingTypeSpecs.erase(Row);
        return Ok;
      }
      Out.K = DecodedType::Primitive;
      Out.BaseName = "IInspectable";
      Out.IsObject = true;
      return true;
    }
    case ELEMENT_TYPE_GENERICINST: {
      if (Pos >= Data.size())
        return false;
      uint8_t SubKind = Data[Pos++];
      bool IsVal = (SubKind == ELEMENT_TYPE_VALUETYPE);
      uint32_t TDR = 0;
      if (!decodeCompressedUInt(Data, Pos, TDR))
        return false;
      uint32_t ArgCount = 0;
      if (!decodeCompressedUInt(Data, Pos, ArgCount))
        return false;
      if (ArgCount > Data.size() - Pos)
        return false;
      StringRef NS, Name;
      Idx.resolveSimpleTypeDefOrRef(TDR, NS, Name);
      Out.K = DecodedType::GenericInst;
      Out.Namespace = NS.str();
      Out.RawName = Name.str();
      Out.ShortName = stripGenericArity(Name).str();
      Out.BaseName = makeFullName(NS, Out.ShortName);
      Out.IsValueType = IsVal;
      Out.GenericArgs.reserve(ArgCount);
      for (uint32_t I = 0; I < ArgCount; ++I) {
        DecodedType Arg;
        if (!decodeTypeImpl(Data, Pos, Arg, VisitingTypeSpecs, Depth + 1))
          return false;
        Out.GenericArgs.push_back(std::move(Arg));
      }
      return true;
    }
    case ELEMENT_TYPE_VAR:
    case ELEMENT_TYPE_MVAR: {
      uint32_t VarIdx = 0;
      if (!decodeCompressedUInt(Data, Pos, VarIdx))
        return false;
      Out.K = DecodedType::GenericVar;
      Out.IsValueType = true;
      if (GenericParams && VarIdx < GenericParams->size())
        Out.BaseName = (*GenericParams)[VarIdx].second;
      else
        Out.BaseName = "T" + std::to_string(VarIdx);
      return true;
    }
    case ELEMENT_TYPE_SZARRAY: {
      auto Elem = std::make_unique<DecodedType>();
      if (!decodeTypeImpl(Data, Pos, *Elem, VisitingTypeSpecs, Depth + 1))
        return false;
      Out.K = DecodedType::SZArray;
      Out.Inner = std::move(Elem);
      return true;
    }
    case ELEMENT_TYPE_BYREF: {
      auto Elem = std::make_unique<DecodedType>();
      if (!decodeTypeImpl(Data, Pos, *Elem, VisitingTypeSpecs, Depth + 1))
        return false;
      Out.K = DecodedType::ByRef;
      Out.Inner = std::move(Elem);
      return true;
    }
    case ELEMENT_TYPE_PTR: {
      auto Elem = std::make_unique<DecodedType>();
      if (!decodeTypeImpl(Data, Pos, *Elem, VisitingTypeSpecs, Depth + 1))
        return false;
      Out.K = DecodedType::Ptr;
      Out.Inner = std::move(Elem);
      return true;
    }
    case ELEMENT_TYPE_ARRAY: {
      auto Elem = std::make_unique<DecodedType>();
      if (!decodeTypeImpl(Data, Pos, *Elem, VisitingTypeSpecs, Depth + 1))
        return false;
      uint32_t Rank = 0, NumSizes = 0, NumLo = 0;
      decodeCompressedUInt(Data, Pos, Rank);
      if (decodeCompressedUInt(Data, Pos, NumSizes)) {
        for (uint32_t I = 0; I < NumSizes; ++I) {
          uint32_t S = 0;
          decodeCompressedUInt(Data, Pos, S);
        }
      }
      if (decodeCompressedUInt(Data, Pos, NumLo)) {
        for (uint32_t I = 0; I < NumLo; ++I) {
          uint32_t L = 0;
          decodeCompressedUInt(Data, Pos, L);
        }
      }
      Out.K = DecodedType::SZArray;
      Out.Inner = std::move(Elem);
      return true;
    }
    default:
      return false;
    }
  }

  bool decodeTypeDefOrRef(uint32_t Coded, DecodedType &Out) const {
    auto [Tbl, Row] = decodeCodedIndex(CodedIndexKind::TypeDefOrRef, Coded);
    if (Row == 0)
      return false;
    if (Tbl == TableId::TypeSpec && Row <= Idx.File.Tables.TypeSpecs.size()) {
      ArrayRef<uint8_t> Sig =
          Idx.File.getBlob(Idx.File.Tables.TypeSpecs[Row - 1].Signature);
      size_t Pos = 0;
      SmallDenseSet<uint32_t, 8> Visiting;
      Visiting.insert(Row);
      return decodeTypeImpl(Sig, Pos, Out, Visiting, /*Depth=*/1);
    }
    StringRef NS, Name;
    if (!Idx.resolveSimpleTypeDefOrRef(Coded, NS, Name))
      return false;
    Out.K = DecodedType::RefType;
    Out.Namespace = NS.str();
    Out.RawName = Name.str();
    Out.ShortName = stripGenericArity(Name).str();
    Out.BaseName = makeFullName(NS, Out.ShortName);
    Out.IsValueType = false;
    return true;
  }

  struct MethodSig {
    uint8_t CallingConv = 0;
    DecodedType RetType;
    std::vector<DecodedType> Params;
  };

  bool decodeMethodSig(ArrayRef<uint8_t> Sig, MethodSig &Out) const {
    if (Sig.empty())
      return false;
    size_t Pos = 0;
    Out.CallingConv = Sig[Pos++];
    if (Out.CallingConv & IMAGE_CEE_CS_CALLCONV_GENERIC) {
      uint32_t GenParamCount = 0;
      if (!decodeCompressedUInt(Sig, Pos, GenParamCount))
        return false;
    }
    uint32_t ParamCount = 0;
    if (!decodeCompressedUInt(Sig, Pos, ParamCount))
      return false;
    if (!decodeType(Sig, Pos, Out.RetType))
      return false;
    if (ParamCount > Sig.size() - Pos)
      return false;
    Out.Params.reserve(ParamCount);
    for (uint32_t I = 0; I < ParamCount; ++I) {
      DecodedType PT;
      if (!decodeType(Sig, Pos, PT))
        return false;
      Out.Params.push_back(std::move(PT));
    }
    return true;
  }

  bool decodeFieldSig(ArrayRef<uint8_t> Sig, DecodedType &Out) const {
    if (Sig.size() < 2)
      return false;
    size_t Pos = 1; // Skip IMAGE_CEE_CS_CALLCONV_FIELD (0x06)
    return decodeType(Sig, Pos, Out);
  }
};

//===----------------------------------------------------------------------===//
// CustomAttribute Blob Decoder
//===----------------------------------------------------------------------===//

struct AttrArg {
  enum Kind : uint8_t { U8, U16, U32, I32, U64, Bool, String, TypeName, Enum };
  Kind K = U32;
  uint64_t IntVal = 0;
  std::string StrVal;
  std::string EnumTypeName;
};

struct DecodedCustomAttr {
  std::string AttrNS;
  std::string AttrName;
  SmallVector<AttrArg, 4> Args;
  SmallVector<std::pair<std::string, AttrArg>, 2> NamedArgs;
};

static bool readSerString(ArrayRef<uint8_t> Blob, size_t &Pos,
                          std::string &Out) {
  std::optional<StringRef> S;
  if (!decodeSerString(Blob, Pos, S))
    return false;
  Out = S ? S->str() : std::string();
  return true;
}

static bool decodeCustomAttribute(const FileIndex &Idx,
                                  const CustomAttributeRow &CA,
                                  DecodedCustomAttr &Out) {
  StringRef ANS, AName;
  ArrayRef<uint8_t> CtorSig;
  if (!Idx.resolveCustomAttrCtor(CA, ANS, AName, CtorSig))
    return false;

  Out.AttrNS = ANS.str();
  Out.AttrName = AName.str();

  SignatureDecoder SigDec(Idx);
  SignatureDecoder::MethodSig MSig;
  if (!SigDec.decodeMethodSig(CtorSig, MSig))
    return false;

  ArrayRef<uint8_t> Blob = Idx.File.getBlob(CA.Value);
  if (Blob.size() < 2 || read16le(Blob.data()) != 0x0001u)
    return MSig.Params.empty();

  size_t Pos = 2;
  for (const DecodedType &PT : MSig.Params) {
    AttrArg Arg;
    if (PT.K == DecodedType::Primitive) {
      if (PT.BaseName == "boolean") {
        if (Pos + 1 > Blob.size())
          return false;
        Arg.K = AttrArg::Bool;
        Arg.IntVal = Blob[Pos++];
      } else if (PT.BaseName == "BYTE" || PT.BaseName == "INT8") {
        if (Pos + 1 > Blob.size())
          return false;
        Arg.K = AttrArg::U8;
        Arg.IntVal = Blob[Pos++];
      } else if (PT.BaseName == "UINT16" || PT.BaseName == "INT16" ||
                 PT.BaseName == "WCHAR") {
        if (Pos + 2 > Blob.size())
          return false;
        Arg.K = AttrArg::U16;
        Arg.IntVal = read16le(Blob.data() + Pos);
        Pos += 2;
      } else if (PT.BaseName == "UINT32") {
        if (Pos + 4 > Blob.size())
          return false;
        Arg.K = AttrArg::U32;
        Arg.IntVal = read32le(Blob.data() + Pos);
        Pos += 4;
      } else if (PT.BaseName == "INT32") {
        if (Pos + 4 > Blob.size())
          return false;
        Arg.K = AttrArg::I32;
        Arg.IntVal = read32le(Blob.data() + Pos);
        Pos += 4;
      } else if (PT.BaseName == "UINT64" || PT.BaseName == "INT64") {
        if (Pos + 8 > Blob.size())
          return false;
        Arg.K = AttrArg::U64;
        Arg.IntVal = read64le(Blob.data() + Pos);
        Pos += 8;
      } else if (PT.BaseName == "HSTRING") {
        Arg.K = AttrArg::String;
        if (!readSerString(Blob, Pos, Arg.StrVal))
          return false;
      } else {
        return false;
      }
    } else if (PT.K == DecodedType::RefType && PT.BaseName == "System.Type") {
      Arg.K = AttrArg::TypeName;
      std::string Raw;
      if (!readSerString(Blob, Pos, Raw))
        return false;
      Arg.StrVal = stripAssemblyQualification(Raw).str();
    } else if (PT.K == DecodedType::ValueType) {
      // Enum parameter in WinRT metadata attributes (32-bit underlying int).
      if (Pos + 4 > Blob.size())
        return false;
      Arg.K = AttrArg::Enum;
      Arg.IntVal = read32le(Blob.data() + Pos);
      Arg.EnumTypeName = PT.ShortName;
      Pos += 4;
    } else {
      return false;
    }
    Out.Args.push_back(std::move(Arg));
  }

  // Decode optional ECMA-335 II.23.3 named arguments (fields/properties).
  if (Pos + 2 <= Blob.size()) {
    uint16_t NumNamed = read16le(Blob.data() + Pos);
    Pos += 2;
    for (uint16_t N = 0; N < NumNamed; ++N) {
      if (Pos + 2 > Blob.size())
        break;
      uint8_t Kind = Blob[Pos++]; // 0x53 = FIELD, 0x54 = PROPERTY
      if (Kind != 0x53u && Kind != 0x54u)
        break;
      uint8_t FieldType = Blob[Pos++];
      std::string EnumType;
      if (FieldType == 0x55u) {
        if (!readSerString(Blob, Pos, EnumType))
          break;
      }
      std::string FieldName;
      if (!readSerString(Blob, Pos, FieldName))
        break;
      AttrArg NArg;
      bool Ok = true;
      switch (FieldType) {
      case ELEMENT_TYPE_BOOLEAN:
        if (Pos + 1 > Blob.size()) {
          Ok = false;
        } else {
          NArg.K = AttrArg::Bool;
          NArg.IntVal = Blob[Pos++];
        }
        break;
      case ELEMENT_TYPE_I1:
      case ELEMENT_TYPE_U1:
        if (Pos + 1 > Blob.size()) {
          Ok = false;
        } else {
          NArg.K = AttrArg::U8;
          NArg.IntVal = Blob[Pos++];
        }
        break;
      case ELEMENT_TYPE_CHAR:
      case ELEMENT_TYPE_I2:
      case ELEMENT_TYPE_U2:
        if (Pos + 2 > Blob.size()) {
          Ok = false;
        } else {
          NArg.K = AttrArg::U16;
          NArg.IntVal = read16le(Blob.data() + Pos);
          Pos += 2;
        }
        break;
      case ELEMENT_TYPE_I4:
        if (Pos + 4 > Blob.size()) {
          Ok = false;
        } else {
          NArg.K = AttrArg::I32;
          NArg.IntVal = read32le(Blob.data() + Pos);
          Pos += 4;
        }
        break;
      case ELEMENT_TYPE_U4:
      case ELEMENT_TYPE_R4:
        if (Pos + 4 > Blob.size()) {
          Ok = false;
        } else {
          NArg.K = AttrArg::U32;
          NArg.IntVal = read32le(Blob.data() + Pos);
          Pos += 4;
        }
        break;
      case ELEMENT_TYPE_I8:
      case ELEMENT_TYPE_U8:
      case ELEMENT_TYPE_R8:
        if (Pos + 8 > Blob.size()) {
          Ok = false;
        } else {
          NArg.K = AttrArg::U64;
          NArg.IntVal = read64le(Blob.data() + Pos);
          Pos += 8;
        }
        break;
      case ELEMENT_TYPE_STRING:
        NArg.K = AttrArg::String;
        Ok = readSerString(Blob, Pos, NArg.StrVal);
        break;
      case 0x50u: { // System.Type
        NArg.K = AttrArg::TypeName;
        std::string Raw;
        Ok = readSerString(Blob, Pos, Raw);
        if (Ok)
          NArg.StrVal = stripAssemblyQualification(Raw).str();
        break;
      }
      case 0x55u: // Enum (32-bit underlying int)
        if (Pos + 4 > Blob.size()) {
          Ok = false;
        } else {
          NArg.K = AttrArg::Enum;
          NArg.IntVal = read32le(Blob.data() + Pos);
          NArg.EnumTypeName = EnumType;
          Pos += 4;
        }
        break;
      default:
        Ok = false;
        break;
      }
      if (!Ok)
        break;
      Out.NamedArgs.push_back({std::move(FieldName), std::move(NArg)});
    }
  }
  return true;
}

//===----------------------------------------------------------------------===//
// Namespace Emitter
//===----------------------------------------------------------------------===//

struct TypeDefItem {
  const FileIndex *Idx = nullptr;
  uint32_t TDIdx = 0; // 1-based TypeDef row
  WinRTTypeKind Kind = WinRTTypeKind::Unknown;
  std::string Namespace;
  std::string ShortName; // Un-backticked name
  std::string RawName;
};

struct GenericInstEntry {
  std::string BaseNamespace;
  std::string FullText; // e.g. Windows.Foundation.Collections.IVector<HSTRING>

  bool operator<(const GenericInstEntry &Other) const {
    return FullText < Other.FullText;
  }
};

struct IdlNamespaceOrder {
  bool operator()(const std::string &A, const std::string &B) const {
    return (A + ".idl") < (B + ".idl");
  }
};

static bool isFoundationOrPrimitiveType(const DecodedType &T) {
  switch (T.K) {
  case DecodedType::Void:
  case DecodedType::Primitive:
    return true;
  case DecodedType::ValueType:
  case DecodedType::RefType:
    return T.Namespace == "Windows.Foundation" ||
           StringRef(T.Namespace).starts_with("Windows.Foundation.");
  case DecodedType::GenericInst:
    if (T.Namespace != "Windows.Foundation" &&
        !StringRef(T.Namespace).starts_with("Windows.Foundation."))
      return false;
    for (const DecodedType &Arg : T.GenericArgs)
      if (!isFoundationOrPrimitiveType(Arg))
        return false;
    return true;
  case DecodedType::SZArray:
  case DecodedType::ByRef:
  case DecodedType::Ptr:
    return T.Inner ? isFoundationOrPrimitiveType(*T.Inner) : true;
  case DecodedType::GenericVar:
    return false;
  }
  return false;
}

static bool isSkippedBuiltInType(StringRef NS, StringRef RawName) {
  if (NS == "Windows.Foundation") {
    if (RawName.contains('`'))
      return true;
    return RawName == "AsyncStatus" || RawName == "IAsyncInfo" ||
           RawName == "EventRegistrationToken" || RawName == "HResult" ||
           RawName == "FoundationContract";
  }
  if (NS == "Windows.Foundation.Collections") {
    if (RawName.contains('`'))
      return true;
    return RawName == "CollectionChange" ||
           RawName == "IVectorChangedEventArgs";
  }
  if (NS == "Windows.Foundation.Metadata") {
    return RawName == "AttributeTargets" || RawName == "CompositionType" ||
           RawName == "DeprecationType" || RawName == "FeatureStage" ||
           RawName == "MarshalingType" || RawName == "Platform" ||
           RawName == "ThreadingModel";
  }
  return false;
}

struct DecompileOptions {
  std::string OutDir = ".";
  std::string VersionStr = "8.00.0021";
  std::vector<std::string> BannerLines;
  bool EmitUtf8Bom = false;
  bool NoSystemDeclares = false;
};

static void emitNamespaceOpen(raw_ostream &OS, ArrayRef<StringRef> Parts) {
  for (size_t I = 0; I < Parts.size(); ++I) {
    std::string Ind(I * 4, ' ');
    OS << Ind << "namespace " << Parts[I] << "\r\n";
    OS << Ind << "{\r\n";
  }
}

static void emitNamespaceClose(raw_ostream &OS, ArrayRef<StringRef> Parts) {
  for (size_t I = Parts.size(); I > 0; --I) {
    std::string Ind((I - 1) * 4, ' ');
    OS << Ind << "}\r\n";
  }
}

static void sortAndDedup(std::vector<std::string> &V) {
  std::sort(V.begin(), V.end());
  V.erase(std::unique(V.begin(), V.end()), V.end());
}

class NamespaceEmitter {
public:
  NamespaceEmitter(StringRef NS, ArrayRef<TypeDefItem> Items,
                   const StringMap<WinRTTypeKind> &GlobalTypeKinds,
                   const StringSet<> &EmittedNamespaces,
                   const DecompileOptions &Opts)
      : CurNS(NS.str()), Items(Items.begin(), Items.end()),
        GlobalTypeKinds(GlobalTypeKinds), EmittedNamespaces(EmittedNamespaces),
        Opts(Opts) {}

  std::string emit() {
    // Sort local types by (WinRTTypeKind, IsDirectInCurNS, Namespace, ShortName)
    // so folded sub-namespace types (e.g. Windows.Foundation.Collections inside
    // Windows.Foundation.idl) appear first within their kind group, matching
    // Microsoft winmdidl.exe.
    std::sort(Items.begin(), Items.end(),
              [this](const TypeDefItem &A, const TypeDefItem &B) {
                if (A.Kind != B.Kind)
                  return static_cast<uint8_t>(A.Kind) <
                         static_cast<uint8_t>(B.Kind);
                bool ADirect = (A.Namespace == CurNS);
                bool BDirect = (B.Namespace == CurNS);
                if (ADirect != BDirect)
                  return !ADirect;
                if (A.Namespace != B.Namespace)
                  return A.Namespace < B.Namespace;
                return A.ShortName < B.ShortName;
              });

    // Pre-emit type definitions so we gather all referenced external
    // namespaces, cross-namespace forward declarations, and generic
    // instantiations before writing Sections 1-3.
    std::vector<std::string> TypeBlocks;
    TypeBlocks.reserve(Items.size());
    for (const TypeDefItem &Item : Items) {
      if (Item.Kind == WinRTTypeKind::ApiContract)
        UsesContract = true;
      std::string Block = emitTypeDefinition(Item);
      if (!Block.empty())
        TypeBlocks.push_back(std::move(Block));
    }

    SmallVector<StringRef, 8> CurNSParts;
    StringRef(CurNS).split(CurNSParts, '.', /*MaxSplit=*/-1,
                           /*KeepEmpty=*/false);

    std::string Out;
    raw_string_ostream OS(Out);

    // ------------------------------------------------------------------
    // Section 1: File Banner & Standard Imports
    // ------------------------------------------------------------------
    if (!Opts.BannerLines.empty()) {
      OS << "//\r\n";
      for (const std::string &Line : Opts.BannerLines) {
        if (Line.empty())
          OS << "//\r\n";
        else
          OS << "// " << Line << "\r\n";
      }
    }
    OS << "//\r\n";
    OS << "// File generated by WinMDIDL version " << Opts.VersionStr
       << "\r\n";
    OS << "//\r\n";
    OS << "\r\n";

    OS << "import \"inspectable.idl\";\r\n";
    OS << "import \"AsyncInfo.idl\";\r\n";
    OS << "import \"EventToken.idl\";\r\n";
    if (UsesContract)
      OS << "import \"windowscontracts.idl\";\r\n";
    if (CurNS == "Windows.Foundation")
      OS << "import \"IVectorChangedEventArgs.idl\";\r\n";
    else
      OS << "import \"Windows.Foundation.idl\";\r\n";

    for (const std::string &ExtNS : ExtImports) {
      if (ExtNS == CurNS || isSystemBuiltInNamespace(ExtNS) ||
          ExtNS == "Windows.Foundation")
        continue;
      if (ExtNS == "Windows.Foundation.Collections" &&
          !EmittedNamespaces.contains(ExtNS))
        continue;
      OS << "import \"" << ExtNS << ".idl\";\r\n";
    }
    OS << "\r\n";

    // ------------------------------------------------------------------
    // Section 2: // Forward Declare
    // ------------------------------------------------------------------
    OS << "// Forward Declare\r\n";
    for (const auto &KV : ExtForwardDecls) {
      const std::string &ExtNS = KV.first;
      const auto &Decls = KV.second;
      if (Decls.empty())
        continue;
      SmallVector<StringRef, 8> Parts;
      StringRef(ExtNS).split(Parts, '.', /*MaxSplit=*/-1, /*KeepEmpty=*/false);
      emitNamespaceOpen(OS, Parts);
      std::string Ind(Parts.size() * 4, ' ');
      bool First = true;
      for (const auto &Entry : Decls) {
        if (!First)
          OS << "\r\n";
        First = false;
        emitForwardDeclLine(OS, Ind, Entry.second, Entry.first);
      }
      emitNamespaceClose(OS, Parts);
    }

    bool HasLocalForwardDecls =
        std::any_of(Items.begin(), Items.end(), [](const TypeDefItem &Item) {
          return Item.RawName.find('`') == std::string::npos;
        });
    if (HasLocalForwardDecls) {
      emitNamespaceOpen(OS, CurNSParts);
      std::string Ind(CurNSParts.size() * 4, ' ');
      bool First = true;
      for (const TypeDefItem &Item : Items) {
        // Generic types are declared via generic instantiation blocks.
        if (Item.RawName.find('`') != std::string::npos)
          continue;
        if (!First)
          OS << "\r\n";
        First = false;
        if (Item.Namespace != CurNS &&
            StringRef(Item.Namespace).starts_with(CurNS + ".")) {
          StringRef SubNS =
              StringRef(Item.Namespace).drop_front(CurNS.size() + 1);
          SmallVector<StringRef, 4> SubParts;
          SubNS.split(SubParts, '.', /*MaxSplit=*/-1, /*KeepEmpty=*/false);
          emitSubNamespaceOpen(OS, CurNSParts.size(), SubParts);
          std::string SubInd((CurNSParts.size() + SubParts.size()) * 4, ' ');
          emitForwardDeclLine(OS, SubInd, Item.Kind, Item.ShortName);
          emitSubNamespaceClose(OS, CurNSParts.size(), SubParts);
        } else {
          emitForwardDeclLine(OS, Ind, Item.Kind, Item.ShortName);
        }
      }
      emitNamespaceClose(OS, CurNSParts);
    }
    OS << "\r\n";

    // ------------------------------------------------------------------
    // Section 3: // Generic instantiations
    // ------------------------------------------------------------------
    OS << "// Generic instantiations\r\n";
    std::vector<GenericInstEntry> FilteredDeclares;
    for (const auto &GI : GenericDeclares) {
      if (Opts.NoSystemDeclares && (GI.BaseNamespace == "Windows" ||
                                    StringRef(GI.BaseNamespace)
                                        .starts_with("Windows.")))
        continue;
      FilteredDeclares.push_back(GI);
    }
    if (!FilteredDeclares.empty()) {
      emitNamespaceOpen(OS, CurNSParts);
      std::string Ind(CurNSParts.size() * 4, ' ');
      OS << Ind << "declare\r\n";
      OS << Ind << "{\r\n";
      for (size_t I = 0; I < FilteredDeclares.size(); ++I) {
        if (I > 0)
          OS << "\r\n";
        OS << Ind << "    interface " << FilteredDeclares[I].FullText
           << ";\r\n";
      }
      OS << Ind << "}\r\n";
      emitNamespaceClose(OS, CurNSParts);
    }
    OS << "\r\n";

    // ------------------------------------------------------------------
    // Section 4: // Type definition
    // ------------------------------------------------------------------
    OS << "// Type definition\r\n";
    if (!TypeBlocks.empty()) {
      emitNamespaceOpen(OS, CurNSParts);
      for (size_t I = 0; I < TypeBlocks.size(); ++I) {
        if (I > 0)
          OS << "\r\n";
        OS << TypeBlocks[I];
      }
      emitNamespaceClose(OS, CurNSParts);
    }

    return Out;
  }

private:
  std::string CurNS;
  std::vector<TypeDefItem> Items;
  const StringMap<WinRTTypeKind> &GlobalTypeKinds;
  const StringSet<> &EmittedNamespaces;
  const DecompileOptions &Opts;

  bool UsesContract = false;
  std::set<std::string, IdlNamespaceOrder> ExtImports;
  std::map<std::string, std::map<std::string, WinRTTypeKind>, IdlNamespaceOrder>
      ExtForwardDecls;
  std::set<GenericInstEntry> GenericDeclares;

  static void emitSubNamespaceOpen(raw_ostream &OS, size_t BaseDepth,
                                   ArrayRef<StringRef> SubParts) {
    for (size_t I = 0; I < SubParts.size(); ++I) {
      std::string Ind((BaseDepth + I) * 4, ' ');
      OS << Ind << "namespace " << SubParts[I] << "\r\n";
      OS << Ind << "{\r\n";
    }
  }

  static void emitSubNamespaceClose(raw_ostream &OS, size_t BaseDepth,
                                    ArrayRef<StringRef> SubParts) {
    for (size_t I = SubParts.size(); I > 0; --I) {
      std::string Ind((BaseDepth + I - 1) * 4, ' ');
      OS << Ind << "}\r\n";
    }
  }

  static void emitForwardDeclLine(raw_ostream &OS, StringRef Ind,
                                  WinRTTypeKind Kind, StringRef Name) {
    switch (Kind) {
    case WinRTTypeKind::ApiContract:
      OS << Ind << "apicontract " << Name << ";\r\n";
      break;
    case WinRTTypeKind::Enum:
      OS << Ind << "typedef enum " << Name << " " << Name << ";\r\n";
      break;
    case WinRTTypeKind::Struct:
      OS << Ind << "typedef struct " << Name << " " << Name << ";\r\n";
      break;
    case WinRTTypeKind::Delegate:
      OS << Ind << "delegate " << Name << ";\r\n";
      break;
    case WinRTTypeKind::Interface:
      OS << Ind << "interface " << Name << ";\r\n";
      break;
    case WinRTTypeKind::RuntimeClass:
      OS << Ind << "runtimeclass " << Name << ";\r\n";
      break;
    case WinRTTypeKind::Unknown:
      break;
    }
  }

  WinRTTypeKind inferExternalKind(StringRef FullName, StringRef ShortName,
                                  WinRTTypeKind Hint) const {
    auto It = GlobalTypeKinds.find(FullName);
    if (It != GlobalTypeKinds.end() && It->second != WinRTTypeKind::Unknown)
      return It->second;
    if (Hint != WinRTTypeKind::Unknown)
      return Hint;
    if (ShortName.size() >= 2 && ShortName[0] == 'I' &&
        isUpper(ShortName[1]))
      return WinRTTypeKind::Interface;
    if (ShortName.ends_with("Handler") || ShortName.ends_with("Delegate"))
      return WinRTTypeKind::Delegate;
    if (ShortName.ends_with("Contract"))
      return WinRTTypeKind::ApiContract;
    return WinRTTypeKind::RuntimeClass;
  }

  void recordExternalFullName(StringRef FullName,
                              WinRTTypeKind Hint = WinRTTypeKind::Unknown) {
    size_t Dot = FullName.rfind('.');
    if (Dot == StringRef::npos)
      return;
    StringRef NS = FullName.slice(0, Dot);
    StringRef Name = FullName.slice(Dot + 1, FullName.size());
    recordExternalType(NS, Name, Hint);
  }

  void recordExternalType(StringRef NS, StringRef RawName,
                          WinRTTypeKind Hint = WinRTTypeKind::Unknown) {
    if (NS.empty() || NS == CurNS || isSystemBuiltInNamespace(NS))
      return;
    ExtImports.insert(NS.str());
    // Do not forward-declare open generic definitions (Name`Arity) or built-in
    // EventRegistrationToken / AsyncStatus / HResult / IAsyncInfo.
    if (RawName.contains('`'))
      return;
    if (NS == "Windows.Foundation" &&
        (RawName == "EventRegistrationToken" || RawName == "AsyncStatus" ||
         RawName == "HResult" || RawName == "IAsyncInfo"))
      return;
    std::string Full = makeFullName(NS, RawName);
    WinRTTypeKind Kind = inferExternalKind(Full, RawName, Hint);
    auto &Slot = ExtForwardDecls[NS.str()];
    auto It = Slot.find(RawName.str());
    if (It == Slot.end()) {
      Slot.emplace(RawName.str(), Kind);
    } else if (Hint != WinRTTypeKind::Unknown &&
               !GlobalTypeKinds.contains(Full)) {
      It->second = Kind;
    }
  }

  void collectTypeReferences(const DecodedType &T,
                             WinRTTypeKind Hint = WinRTTypeKind::Unknown) {
    switch (T.K) {
    case DecodedType::ValueType:
      recordExternalType(T.Namespace, T.RawName,
                         Hint != WinRTTypeKind::Unknown
                             ? Hint
                             : WinRTTypeKind::Struct);
      break;
    case DecodedType::RefType:
      recordExternalType(T.Namespace, T.RawName, Hint);
      break;
    case DecodedType::GenericInst: {
      if (!T.Namespace.empty() && T.Namespace != CurNS &&
          !isSystemBuiltInNamespace(T.Namespace))
        ExtImports.insert(T.Namespace);
      for (const DecodedType &Arg : T.GenericArgs)
        collectTypeReferences(Arg);
      if (!T.IsValueType && !T.containsGenericVar()) {
        if (CurNS != "Windows.Foundation" && isFoundationOrPrimitiveType(T))
          break;
        GenericDeclares.insert({T.Namespace, T.formatGenericBaseAndArgs()});
      }
      break;
    }
    case DecodedType::SZArray:
    case DecodedType::ByRef:
    case DecodedType::Ptr:
      if (T.Inner)
        collectTypeReferences(*T.Inner, Hint);
      break;
    case DecodedType::Void:
    case DecodedType::Primitive:
    case DecodedType::GenericVar:
      break;
    }
  }

  /// Format WinRT metadata attributes common to types, enum values, methods,
  /// and interface implementations. Returns true if the attribute was handled.
  bool formatCommonWinRTAttr(const DecodedCustomAttr &DCA,
                             std::vector<std::string> &OutAttrs,
                             bool AllowRemoteAsync = false) {
    if (DCA.AttrName == "ContractVersionAttribute" && DCA.Args.size() >= 2 &&
        (DCA.Args[0].K == AttrArg::TypeName ||
         DCA.Args[0].K == AttrArg::String)) {
      UsesContract = true;
      recordExternalFullName(DCA.Args[0].StrVal, WinRTTypeKind::ApiContract);
      OutAttrs.push_back(
          "[contract(" + DCA.Args[0].StrVal + ", " +
          formatContractVersion(static_cast<uint32_t>(DCA.Args[1].IntVal)) +
          ")]");
      return true;
    }
    if (DCA.AttrName == "VersionAttribute" && !DCA.Args.empty()) {
      OutAttrs.push_back(
          "[version(" +
          formatHexVersion(static_cast<uint32_t>(DCA.Args[0].IntVal)) + ")]");
      return true;
    }
    if (DCA.AttrName == "DeprecatedAttribute" && DCA.Args.size() >= 3) {
      OutAttrs.push_back(formatDeprecatedAttr(DCA));
      return true;
    }
    if (DCA.AttrName == "ExperimentalAttribute") {
      OutAttrs.push_back("[experimental]");
      return true;
    }
    if (DCA.AttrName == "WebHostHiddenAttribute") {
      OutAttrs.push_back("[webhosthidden]");
      return true;
    }
    if (AllowRemoteAsync && DCA.AttrName == "RemoteAsyncAttribute") {
      OutAttrs.push_back("[remote_async]");
      return true;
    }
    return false;
  }

  /// Format custom attributes attached to a TypeDef into sorted `[...]` lines.
  void collectTypeAttributes(const FileIndex &Idx, uint32_t TDIdx,
                             WinRTTypeKind Kind,
                             std::vector<std::string> &OutAttrs,
                             bool &OutIsFlags) {
    OutIsFlags = false;
    auto It = Idx.Attrs.find(makeParentKey(TableId::TypeDef, TDIdx));
    if (It == Idx.Attrs.end())
      return;

    for (const CustomAttributeRow *CA : It->second) {
      DecodedCustomAttr DCA;
      if (!decodeCustomAttribute(Idx, *CA, DCA))
        continue;

      if (DCA.AttrNS == "System" && DCA.AttrName == "FlagsAttribute") {
        OutIsFlags = true;
        OutAttrs.push_back("[flags]");
        continue;
      }
      if (DCA.AttrNS != "Windows.Foundation.Metadata")
        continue;

      if (DCA.AttrName == "GuidAttribute" && DCA.Args.size() == 11) {
        WindowsGUID G;
        G.Data1 = static_cast<uint32_t>(DCA.Args[0].IntVal);
        G.Data2 = static_cast<uint16_t>(DCA.Args[1].IntVal);
        G.Data3 = static_cast<uint16_t>(DCA.Args[2].IntVal);
        for (size_t I = 0; I < 8; ++I)
          G.Data4[I] = static_cast<uint8_t>(DCA.Args[3 + I].IntVal);
        OutAttrs.push_back("[uuid(" + G.formatCanonical(/*Upper=*/true) + ")]");
      } else if (DCA.AttrName == "ContractVersionAttribute" &&
                 DCA.Args.size() == 1) {
        UsesContract = true;
        (void)Kind;
        OutAttrs.push_back(
            "[contractversion(" +
            formatContractVersion(static_cast<uint32_t>(DCA.Args[0].IntVal)) +
            ")]");
      } else if (formatCommonWinRTAttr(DCA, OutAttrs,
                                       /*AllowRemoteAsync=*/true)) {
        continue;
      } else if (DCA.AttrName == "ExclusiveToAttribute" &&
                 DCA.Args.size() == 1) {
        recordExternalFullName(DCA.Args[0].StrVal,
                               WinRTTypeKind::RuntimeClass);
        OutAttrs.push_back("[exclusiveto(" + DCA.Args[0].StrVal + ")]");
      } else if (DCA.AttrName == "ActivatableAttribute") {
        if (DCA.Args.size() == 1) {
          OutAttrs.push_back(
              "[activatable(" +
              formatHexVersion(static_cast<uint32_t>(DCA.Args[0].IntVal)) +
              ")]");
        } else if (DCA.Args.size() == 2) {
          if (DCA.Args[0].K == AttrArg::TypeName) {
            recordExternalFullName(DCA.Args[0].StrVal,
                                   WinRTTypeKind::Interface);
            OutAttrs.push_back(
                "[activatable(" + DCA.Args[0].StrVal + ", " +
                formatHexVersion(static_cast<uint32_t>(DCA.Args[1].IntVal)) +
                ")]");
          } else if (DCA.Args[1].K == AttrArg::String ||
                     DCA.Args[1].K == AttrArg::TypeName) {
            UsesContract = true;
            recordExternalFullName(DCA.Args[1].StrVal,
                                   WinRTTypeKind::ApiContract);
            OutAttrs.push_back(
                "[activatable(" + DCA.Args[1].StrVal + ", " +
                formatContractVersion(
                    static_cast<uint32_t>(DCA.Args[0].IntVal)) +
                ")]");
          } else {
            OutAttrs.push_back(
                "[activatable(" +
                formatHexVersion(static_cast<uint32_t>(DCA.Args[0].IntVal)) +
                ")]");
          }
        } else if (DCA.Args.size() >= 3 && DCA.Args[0].K == AttrArg::TypeName) {
          recordExternalFullName(DCA.Args[0].StrVal, WinRTTypeKind::Interface);
          if (DCA.Args[2].K == AttrArg::String ||
              DCA.Args[2].K == AttrArg::TypeName) {
            UsesContract = true;
            recordExternalFullName(DCA.Args[2].StrVal,
                                   WinRTTypeKind::ApiContract);
            OutAttrs.push_back(
                "[activatable(" + DCA.Args[0].StrVal + ", " +
                DCA.Args[2].StrVal + ", " +
                formatContractVersion(
                    static_cast<uint32_t>(DCA.Args[1].IntVal)) +
                ")]");
          } else {
            OutAttrs.push_back(
                "[activatable(" + DCA.Args[0].StrVal + ", " +
                formatHexVersion(static_cast<uint32_t>(DCA.Args[1].IntVal)) +
                ")]");
          }
        }
      } else if (DCA.AttrName == "StaticAttribute" && DCA.Args.size() >= 2 &&
                 DCA.Args[0].K == AttrArg::TypeName) {
        recordExternalFullName(DCA.Args[0].StrVal, WinRTTypeKind::Interface);
        if (DCA.Args.size() >= 3 && (DCA.Args[2].K == AttrArg::String ||
                                     DCA.Args[2].K == AttrArg::TypeName)) {
          UsesContract = true;
          recordExternalFullName(DCA.Args[2].StrVal,
                                 WinRTTypeKind::ApiContract);
          OutAttrs.push_back(
              "[static(" + DCA.Args[0].StrVal + ", " + DCA.Args[2].StrVal +
              ", " +
              formatContractVersion(static_cast<uint32_t>(DCA.Args[1].IntVal)) +
              ")]");
        } else {
          OutAttrs.push_back(
              "[static(" + DCA.Args[0].StrVal + ", " +
              formatHexVersion(static_cast<uint32_t>(DCA.Args[1].IntVal)) +
              ")]");
        }
      } else if (DCA.AttrName == "ComposableAttribute" &&
                 DCA.Args.size() >= 3 && DCA.Args[0].K == AttrArg::TypeName) {
        recordExternalFullName(DCA.Args[0].StrVal, WinRTTypeKind::Interface);
        StringRef CompKind =
            (DCA.Args[1].IntVal == 1) ? "protected" : "public";
        if (DCA.Args.size() >= 4 && (DCA.Args[3].K == AttrArg::String ||
                                     DCA.Args[3].K == AttrArg::TypeName)) {
          UsesContract = true;
          recordExternalFullName(DCA.Args[3].StrVal,
                                 WinRTTypeKind::ApiContract);
          OutAttrs.push_back(
              "[composable(" + DCA.Args[0].StrVal + ", " + CompKind.str() +
              ", " + DCA.Args[3].StrVal + ", " +
              formatContractVersion(static_cast<uint32_t>(DCA.Args[2].IntVal)) +
              ")]");
        } else {
          OutAttrs.push_back(
              "[composable(" + DCA.Args[0].StrVal + ", " + CompKind.str() +
              ", " +
              formatHexVersion(static_cast<uint32_t>(DCA.Args[2].IntVal)) +
              ")]");
        }
      } else if (DCA.AttrName == "MarshalingBehaviorAttribute" &&
                 !DCA.Args.empty()) {
        StringRef Val;
        switch (DCA.Args[0].IntVal) {
        case 1:
          Val = "none";
          break;
        case 2:
          Val = "agile";
          break;
        case 3:
          Val = "standard";
          break;
        default:
          break;
        }
        if (!Val.empty())
          OutAttrs.push_back("[marshaling_behavior(" + Val.str() + ")]");
      } else if (DCA.AttrName == "ThreadingAttribute" && !DCA.Args.empty()) {
        StringRef Val;
        switch (DCA.Args[0].IntVal) {
        case 1:
          Val = "sta";
          break;
        case 2:
          Val = "mta";
          break;
        case 3:
          Val = "both";
          break;
        default:
          break;
        }
        if (!Val.empty())
          OutAttrs.push_back("[threading(" + Val.str() + ")]");
      } else if (DCA.AttrName == "DualApiPartitionAttribute") {
        OutAttrs.push_back(formatDualApiPartitionAttr(DCA));
      }
    }

    sortAndDedup(OutAttrs);
  }

  static std::string formatDualApiPartitionAttr(const DecodedCustomAttr &DCA) {
    for (const auto &NA : DCA.NamedArgs) {
      if (StringRef(NA.first).equals_insensitive("version"))
        return "[dualapipartition(version=" +
               formatHexVersion(static_cast<uint32_t>(NA.second.IntVal)) + ")]";
    }
    if (!DCA.Args.empty())
      return "[dualapipartition(version=" +
             formatHexVersion(static_cast<uint32_t>(DCA.Args[0].IntVal)) + ")]";
    return "[dualapipartition]";
  }

  std::string formatDeprecatedAttr(const DecodedCustomAttr &DCA) {
    StringRef DepType = (DCA.Args[1].IntVal == 1) ? "remove" : "deprecate";
    std::string Msg = escapeIDLString(DCA.Args[0].StrVal);
    if (DCA.Args.size() >= 4 && (DCA.Args[3].K == AttrArg::String ||
                                 DCA.Args[3].K == AttrArg::TypeName)) {
      UsesContract = true;
      recordExternalFullName(DCA.Args[3].StrVal, WinRTTypeKind::ApiContract);
      return "[deprecated(\"" + Msg + "\", " + DepType.str() + ", " +
             DCA.Args[3].StrVal + ", " +
             formatContractVersion(static_cast<uint32_t>(DCA.Args[2].IntVal)) +
             ")]";
    }
    return "[deprecated(\"" + Msg + "\", " + DepType.str() + ", " +
           formatHexVersion(static_cast<uint32_t>(DCA.Args[2].IntVal)) + ")]";
  }

  std::string formatGenericParamDecl(const FileIndex &Idx,
                                     uint32_t TDIdx) const {
    auto It = Idx.TypeGenericParams.find(TDIdx);
    if (It == Idx.TypeGenericParams.end() || It->second.empty())
      return "";
    std::string S = "<";
    for (size_t I = 0; I < It->second.size(); ++I) {
      if (I > 0)
        S += ", ";
      S += It->second[I].second;
    }
    S.push_back('>');
    return S;
  }

  /// Format a method's parameter list (including C-style array expansion and
  /// `[out] [retval]` return value parameter).
  std::string formatMethodParams(
      const FileIndex &Idx, uint32_t MDIdx,
      const SignatureDecoder::MethodSig &MSig, bool IsPropGet,
      bool IsEventAdd) {
    // Map Param.Sequence -> ParamRow (Sequence 0 is return value, 1..N are
    // parameters).
    DenseMap<uint16_t, const ParamRow *> ParamsBySeq;
    auto [PBeg, PEnd] = Idx.File.getParamRange(MDIdx);
    for (uint32_t RawP = PBeg; RawP < PEnd; ++RawP) {
      uint32_t PIdx = Idx.File.resolveParamIndex(RawP);
      if (PIdx >= 1 && PIdx <= Idx.File.Tables.Params.size()) {
        const ParamRow &PR = Idx.File.Tables.Params[PIdx - 1];
        ParamsBySeq[PR.Sequence] = &PR;
      }
    }

    SmallVector<std::string, 8> Parts;
    for (size_t I = 0; I < MSig.Params.size(); ++I) {
      const DecodedType &PT = MSig.Params[I];
      collectTypeReferences(PT);

      uint16_t Seq = static_cast<uint16_t>(I + 1);
      uint16_t PFlags = pdIn;
      std::string PName = "param" + std::to_string(I);
      if (auto It = ParamsBySeq.find(Seq); It != ParamsBySeq.end()) {
        PFlags = It->second->Flags;
        StringRef N = Idx.File.getString(It->second->Name);
        if (!N.empty())
          PName = N.str();
      }
      bool IsOut = (PFlags & pdOut) != 0;

      // ReceiveArray: ByRef(SZArray(T))
      if (PT.K == DecodedType::ByRef && PT.Inner &&
          PT.Inner->K == DecodedType::SZArray && PT.Inner->Inner) {
        std::string SzName = "__" + PName + "Size";
        std::string ElemAbi = PT.Inner->Inner->formatAbi();
        Parts.push_back("[out] UINT32* " + SzName);
        Parts.push_back("[out] [size_is(, *" + SzName + ")] " + ElemAbi +
                        "** " + PName);
        continue;
      }

      // PassArray ([in] SZArray(T)) or FillArray ([out] SZArray(T))
      if (PT.K == DecodedType::SZArray && PT.Inner) {
        std::string SzName = "__" + PName + "Size";
        std::string ElemAbi = PT.Inner->formatAbi();
        Parts.push_back("[in] UINT32 " + SzName);
        if (IsOut)
          Parts.push_back("[out] [size_is(" + SzName + ")] " + ElemAbi + "* " +
                          PName);
        else
          Parts.push_back("[in] [size_is(" + SzName + ")] " + ElemAbi + "* " +
                          PName);
        continue;
      }

      // Regular [out] or [in] parameter
      if (IsOut || PT.K == DecodedType::ByRef) {
        std::string AbiT = PT.formatAbi();
        if (PT.K != DecodedType::ByRef && PT.K != DecodedType::Ptr)
          AbiT.push_back('*');
        Parts.push_back("[out] " + AbiT + " " + PName);
      } else {
        Parts.push_back("[in] " + PT.formatAbi() + " " + PName);
      }
    }

    // Append [out] [retval] parameter when return type is non-void.
    if (MSig.RetType.K != DecodedType::Void) {
      collectTypeReferences(MSig.RetType);
      std::string RetName;
      if (auto It = ParamsBySeq.find(0); It != ParamsBySeq.end()) {
        StringRef N = Idx.File.getString(It->second->Name);
        if (!N.empty())
          RetName = N.str();
      }
      if (RetName.empty()) {
        if (IsPropGet)
          RetName = "value";
        else if (IsEventAdd)
          RetName = "token";
        else
          RetName = "result";
      }

      if (MSig.RetType.K == DecodedType::SZArray && MSig.RetType.Inner) {
        std::string SzName = "__" + RetName + "Size";
        std::string ElemAbi = MSig.RetType.Inner->formatAbi();
        Parts.push_back("[out] UINT32* " + SzName);
        Parts.push_back("[out] [retval] [size_is(, *" + SzName + ")] " +
                        ElemAbi + "** " + RetName);
      } else {
        Parts.push_back("[out] [retval] " + MSig.RetType.formatAbi() + "* " +
                        RetName);
      }
    }

    std::string Res;
    for (size_t I = 0; I < Parts.size(); ++I) {
      if (I > 0)
        Res += ", ";
      Res += Parts[I];
    }
    return Res;
  }

  std::string emitTypeDefinition(const TypeDefItem &Item) {
    SmallVector<StringRef, 8> CurParts;
    StringRef(CurNS).split(CurParts, '.', /*MaxSplit=*/-1, /*KeepEmpty=*/false);
    SmallVector<StringRef, 4> SubParts;
    bool IsFoldedSubNS =
        (Item.Namespace != CurNS &&
         StringRef(Item.Namespace).starts_with(CurNS + "."));
    if (IsFoldedSubNS) {
      StringRef SubNS = StringRef(Item.Namespace).drop_front(CurNS.size() + 1);
      SubNS.split(SubParts, '.', /*MaxSplit=*/-1, /*KeepEmpty=*/false);
    }

    std::string Ind((CurParts.size() + SubParts.size()) * 4, ' ');
    std::string InnerInd = Ind + "    ";

    const FileIndex &Idx = *Item.Idx;
    uint32_t TDIdx = Item.TDIdx;
    const TypeDefRow &TD = Idx.File.Tables.TypeDefs[TDIdx - 1];

    std::vector<std::string> TypeAttrs;
    bool IsFlags = false;
    collectTypeAttributes(Idx, TDIdx, Item.Kind, TypeAttrs, IsFlags);

    std::string Block;
    raw_string_ostream OS(Block);

    if (IsFoldedSubNS)
      emitSubNamespaceOpen(OS, CurParts.size(), SubParts);

    auto emitAttrs = [&]() {
      for (const std::string &A : TypeAttrs)
        OS << Ind << A << "\r\n";
    };

    switch (Item.Kind) {
    case WinRTTypeKind::ApiContract: {
      emitAttrs();
      OS << Ind << "apicontract " << Item.ShortName << "\r\n";
      OS << Ind << "{\r\n";
      OS << Ind << "}\r\n";
      break;
    }

    case WinRTTypeKind::Enum: {
      emitAttrs();
      OS << Ind << "enum " << Item.ShortName << "\r\n";
      OS << Ind << "{\r\n";

      struct EnumVal {
        std::string Name;
        int64_t SignedVal = 0;
        uint64_t UnsignedVal = 0;
        bool IsUnsigned = false;
        std::vector<std::string> Attrs;
      };
      std::vector<EnumVal> Vals;
      size_t MaxNameLen = 0;

      auto [FBeg, FEnd] = Idx.File.getFieldRange(TDIdx);
      for (uint32_t RawF = FBeg; RawF < FEnd; ++RawF) {
        uint32_t FIdx = Idx.File.resolveFieldIndex(RawF);
        if (FIdx == 0 || FIdx > Idx.File.Tables.Fields.size())
          continue;
        const FieldRow &FR = Idx.File.Tables.Fields[FIdx - 1];
        if ((FR.Flags & fdLiteral) == 0)
          continue;
        StringRef FName = Idx.File.getString(FR.Name);
        if (FName == "value__")
          continue;

        EnumVal EV;
        EV.Name = FName.str();
        MaxNameLen = std::max(MaxNameLen, EV.Name.size());
        if (auto FAIt = Idx.Attrs.find(makeParentKey(TableId::Field, FIdx));
            FAIt != Idx.Attrs.end()) {
          for (const CustomAttributeRow *CA : FAIt->second) {
            DecodedCustomAttr DCA;
            if (!decodeCustomAttribute(Idx, *CA, DCA))
              continue;
            if (DCA.AttrNS != "Windows.Foundation.Metadata")
              continue;
            formatCommonWinRTAttr(DCA, EV.Attrs);
          }
          sortAndDedup(EV.Attrs);
        }
        if (auto CIt = Idx.FieldConstants.find(FIdx);
            CIt != Idx.FieldConstants.end()) {
          const ConstantRow *CR = CIt->second;
          ArrayRef<uint8_t> B = Idx.File.getBlob(CR->Value);
          switch (CR->Type) {
          case ELEMENT_TYPE_I1:
            if (B.size() >= 1) {
              EV.SignedVal = static_cast<int8_t>(B[0]);
              EV.UnsignedVal = B[0];
            }
            break;
          case ELEMENT_TYPE_U1:
            if (B.size() >= 1) {
              EV.IsUnsigned = true;
              EV.UnsignedVal = B[0];
            }
            break;
          case ELEMENT_TYPE_I2:
            if (B.size() >= 2) {
              EV.SignedVal = static_cast<int16_t>(read16le(B.data()));
              EV.UnsignedVal = read16le(B.data());
            }
            break;
          case ELEMENT_TYPE_U2:
            if (B.size() >= 2) {
              EV.IsUnsigned = true;
              EV.UnsignedVal = read16le(B.data());
            }
            break;
          case ELEMENT_TYPE_I4:
            if (B.size() >= 4) {
              EV.SignedVal = static_cast<int32_t>(read32le(B.data()));
              EV.UnsignedVal = read32le(B.data());
            }
            break;
          case ELEMENT_TYPE_U4:
            if (B.size() >= 4) {
              EV.IsUnsigned = true;
              EV.UnsignedVal = read32le(B.data());
            }
            break;
          case ELEMENT_TYPE_I8:
            if (B.size() >= 8) {
              EV.SignedVal = static_cast<int64_t>(read64le(B.data()));
              EV.UnsignedVal = read64le(B.data());
            }
            break;
          case ELEMENT_TYPE_U8:
            if (B.size() >= 8) {
              EV.IsUnsigned = true;
              EV.UnsignedVal = read64le(B.data());
            }
            break;
          default:
            break;
          }
        }
        Vals.push_back(std::move(EV));
      }

      for (size_t I = 0; I < Vals.size(); ++I) {
        const EnumVal &EV = Vals[I];
        for (const std::string &EA : EV.Attrs)
          OS << InnerInd << EA << "\r\n";
        std::string Pad(MaxNameLen - EV.Name.size() + 1, ' ');
        OS << InnerInd << EV.Name << Pad << "= ";
        if (IsFlags) {
          OS << "0x" << format_hex_no_prefix(EV.UnsignedVal, 1, /*Upper=*/true);
        } else if (EV.IsUnsigned) {
          OS << EV.UnsignedVal;
        } else {
          OS << EV.SignedVal;
        }
        if (I + 1 < Vals.size())
          OS << ',';
        OS << "\r\n";
      }
      OS << Ind << "};\r\n";
      break;
    }

    case WinRTTypeKind::Struct: {
      emitAttrs();
      OS << Ind << "struct " << Item.ShortName << "\r\n";
      OS << Ind << "{\r\n";

      SignatureDecoder SigDec(Idx);
      auto [FBeg, FEnd] = Idx.File.getFieldRange(TDIdx);
      for (uint32_t RawF = FBeg; RawF < FEnd; ++RawF) {
        uint32_t FIdx = Idx.File.resolveFieldIndex(RawF);
        if (FIdx == 0 || FIdx > Idx.File.Tables.Fields.size())
          continue;
        const FieldRow &FR = Idx.File.Tables.Fields[FIdx - 1];
        if ((FR.Flags & fdStatic) != 0)
          continue;
        DecodedType FT;
        if (!SigDec.decodeFieldSig(Idx.File.getBlob(FR.Signature), FT))
          continue;
        collectTypeReferences(FT);
        OS << InnerInd << FT.formatAbi() << " " << Idx.File.getString(FR.Name)
           << ";\r\n";
      }
      OS << Ind << "};\r\n";
      break;
    }

    case WinRTTypeKind::Delegate: {
      emitAttrs();
      const auto *GPs = Idx.TypeGenericParams.count(TDIdx)
                            ? &Idx.TypeGenericParams.find(TDIdx)->second
                            : nullptr;
      SignatureDecoder SigDec(Idx, GPs);
      std::string GenDecl = formatGenericParamDecl(Idx, TDIdx);

      std::string ParamList;
      auto [MBeg, MEnd] = Idx.File.getMethodRange(TDIdx);
      for (uint32_t RawM = MBeg; RawM < MEnd; ++RawM) {
        uint32_t MIdx = Idx.File.resolveMethodIndex(RawM);
        if (MIdx == 0 || MIdx > Idx.File.Tables.MethodDefs.size())
          continue;
        const MethodDefRow &MD = Idx.File.Tables.MethodDefs[MIdx - 1];
        if (Idx.File.getString(MD.Name) != "Invoke")
          continue;
        SignatureDecoder::MethodSig MSig;
        if (SigDec.decodeMethodSig(Idx.File.getBlob(MD.Signature), MSig))
          ParamList = formatMethodParams(Idx, MIdx, MSig, false, false);
        break;
      }

      OS << Ind << "delegate\r\n";
      OS << InnerInd << "HRESULT " << Item.ShortName << GenDecl << "("
         << ParamList << ");\r\n";
      break;
    }

    case WinRTTypeKind::Interface: {
      emitAttrs();
      const auto *GPs = Idx.TypeGenericParams.count(TDIdx)
                            ? &Idx.TypeGenericParams.find(TDIdx)->second
                            : nullptr;
      SignatureDecoder SigDec(Idx, GPs);
      std::string GenDecl = formatGenericParamDecl(Idx, TDIdx);

      OS << Ind << "interface " << Item.ShortName << GenDecl
         << " : IInspectable\r\n";

      // Emit `requires` clause from InterfaceImpl rows.
      if (auto ImplIt = Idx.InterfaceImpls.find(TDIdx);
          ImplIt != Idx.InterfaceImpls.end() && !ImplIt->second.empty()) {
        std::vector<std::string> ReqNames;
        for (uint32_t ImplRow : ImplIt->second) {
          const auto &IR = Idx.File.Tables.InterfaceImpls[ImplRow - 1];
          DecodedType ReqT;
          if (SigDec.decodeTypeDefOrRef(IR.Interface, ReqT)) {
            if (ReqT.K == DecodedType::RefType &&
                ReqT.Namespace == "Windows.Foundation" &&
                ReqT.ShortName == "IAsyncInfo") {
              ReqNames.push_back("IAsyncInfo");
            } else {
              collectTypeReferences(ReqT, WinRTTypeKind::Interface);
              ReqNames.push_back(ReqT.formatTypeName());
            }
          }
        }
        if (!ReqNames.empty()) {
          OS << InnerInd << "requires\r\n";
          for (size_t I = 0; I < ReqNames.size(); ++I) {
            OS << InnerInd << "    " << ReqNames[I];
            if (I + 1 < ReqNames.size())
              OS << ',';
            OS << "\r\n";
          }
        }
      }

      OS << Ind << "{\r\n";

      auto [MBeg, MEnd] = Idx.File.getMethodRange(TDIdx);
      for (uint32_t RawM = MBeg; RawM < MEnd; ++RawM) {
        uint32_t MIdx = Idx.File.resolveMethodIndex(RawM);
        if (MIdx == 0 || MIdx > Idx.File.Tables.MethodDefs.size())
          continue;
        const MethodDefRow &MD = Idx.File.Tables.MethodDefs[MIdx - 1];
        StringRef RawMName = Idx.File.getString(MD.Name);
        if (RawMName == ".ctor" || RawMName == ".cctor")
          continue;

        SignatureDecoder::MethodSig MSig;
        if (!SigDec.decodeMethodSig(Idx.File.getBlob(MD.Signature), MSig))
          continue;

        std::vector<std::string> MemberAttrs;
        std::string EmitName = RawMName.str();
        bool IsPropGet = false;
        bool IsEventAdd = false;

        // Check MethodSemantics first.
        if (auto SemIt = Idx.MethodSemantics.find(MIdx);
            SemIt != Idx.MethodSemantics.end()) {
          uint16_t Sem = SemIt->second.Semantics;
          if (Sem & msGetter) {
            MemberAttrs.push_back("[propget]");
            IsPropGet = true;
            if (!SemIt->second.AssocName.empty())
              EmitName = SemIt->second.AssocName;
            else if (RawMName.starts_with("get_"))
              EmitName = RawMName.drop_front(4).str();
          } else if (Sem & msSetter) {
            MemberAttrs.push_back("[propput]");
            if (!SemIt->second.AssocName.empty())
              EmitName = SemIt->second.AssocName;
            else if (RawMName.starts_with("put_"))
              EmitName = RawMName.drop_front(4).str();
          } else if (Sem & msAddOn) {
            MemberAttrs.push_back("[eventadd]");
            IsEventAdd = true;
            if (!SemIt->second.AssocName.empty())
              EmitName = SemIt->second.AssocName;
            else if (RawMName.starts_with("add_"))
              EmitName = RawMName.drop_front(4).str();
          } else if (Sem & msRemoveOn) {
            MemberAttrs.push_back("[eventremove]");
            if (!SemIt->second.AssocName.empty())
              EmitName = SemIt->second.AssocName;
            else if (RawMName.starts_with("remove_"))
              EmitName = RawMName.drop_front(7).str();
          }
        } else if ((MD.Flags & mdSpecialName) != 0) {
          if (RawMName.starts_with("get_")) {
            MemberAttrs.push_back("[propget]");
            IsPropGet = true;
            EmitName = RawMName.drop_front(4).str();
          } else if (RawMName.starts_with("put_")) {
            MemberAttrs.push_back("[propput]");
            EmitName = RawMName.drop_front(4).str();
          } else if (RawMName.starts_with("add_")) {
            MemberAttrs.push_back("[eventadd]");
            IsEventAdd = true;
            EmitName = RawMName.drop_front(4).str();
          } else if (RawMName.starts_with("remove_")) {
            MemberAttrs.push_back("[eventremove]");
            EmitName = RawMName.drop_front(7).str();
          }
        }

        // Collect MethodDef CustomAttributes ([default_overload], [overload],
        // [deprecated], [experimental], [webhosthidden], [remote_async],
        // [contract], [version]).
        if (auto MAIt = Idx.Attrs.find(makeParentKey(TableId::MethodDef, MIdx));
            MAIt != Idx.Attrs.end()) {
          for (const CustomAttributeRow *CA : MAIt->second) {
            DecodedCustomAttr DCA;
            if (!decodeCustomAttribute(Idx, *CA, DCA))
              continue;
            if (DCA.AttrNS != "Windows.Foundation.Metadata")
              continue;
            if (DCA.AttrName == "DefaultOverloadAttribute") {
              MemberAttrs.push_back("[default_overload]");
            } else if (DCA.AttrName == "OverloadAttribute" &&
                       !DCA.Args.empty()) {
              MemberAttrs.push_back("[overload(\"" +
                                    escapeIDLString(RawMName) + "\")]");
              if (!DCA.Args[0].StrVal.empty())
                EmitName = DCA.Args[0].StrVal;
            } else {
              formatCommonWinRTAttr(DCA, MemberAttrs,
                                    /*AllowRemoteAsync=*/true);
            }
          }
        }

        sortAndDedup(MemberAttrs);

        std::string ParamList =
            formatMethodParams(Idx, MIdx, MSig, IsPropGet, IsEventAdd);
        OS << InnerInd;
        for (const std::string &MA : MemberAttrs)
          OS << MA << ' ';
        OS << "HRESULT " << EmitName << "(" << ParamList << ");\r\n";
      }

      OS << Ind << "}\r\n";
      break;
    }

    case WinRTTypeKind::RuntimeClass: {
      emitAttrs();
      OS << Ind << "runtimeclass " << Item.ShortName;

      // Base runtimeclass (if not System.Object).
      StringRef ExtNS, ExtName;
      if (Idx.resolveSimpleTypeDefOrRef(TD.Extends, ExtNS, ExtName) &&
          !(ExtNS == "System" && ExtName == "Object")) {
        recordExternalType(ExtNS, ExtName, WinRTTypeKind::RuntimeClass);
        OS << " : " << makeFullName(ExtNS, stripGenericArity(ExtName));
      }
      OS << "\r\n";
      OS << Ind << "{\r\n";

      SignatureDecoder SigDec(Idx);
      if (auto ImplIt = Idx.InterfaceImpls.find(TDIdx);
          ImplIt != Idx.InterfaceImpls.end()) {
        for (uint32_t ImplRow : ImplIt->second) {
          const auto &IR = Idx.File.Tables.InterfaceImpls[ImplRow - 1];
          DecodedType ItfT;
          if (!SigDec.decodeTypeDefOrRef(IR.Interface, ItfT))
            continue;
          collectTypeReferences(ItfT, WinRTTypeKind::Interface);

          std::vector<std::string> ImplAttrs;
          if (auto IAIt = Idx.Attrs.find(
                  makeParentKey(TableId::InterfaceImpl, ImplRow));
              IAIt != Idx.Attrs.end()) {
            for (const CustomAttributeRow *CA : IAIt->second) {
              DecodedCustomAttr DCA;
              if (!decodeCustomAttribute(Idx, *CA, DCA))
                continue;
              if (DCA.AttrNS != "Windows.Foundation.Metadata")
                continue;
              if (DCA.AttrName == "DefaultAttribute") {
                ImplAttrs.push_back("[default]");
              } else if (DCA.AttrName == "OverridableAttribute") {
                ImplAttrs.push_back("[overridable]");
              } else if (DCA.AttrName == "ProtectedAttribute") {
                ImplAttrs.push_back("[protected]");
              } else {
                formatCommonWinRTAttr(DCA, ImplAttrs);
              }
            }
          }
          sortAndDedup(ImplAttrs);

          OS << InnerInd;
          for (const std::string &IA : ImplAttrs)
            OS << IA << ' ';
          OS << "interface " << ItfT.formatTypeName() << ";\r\n";
        }
      }

      OS << Ind << "}\r\n";
      break;
    }

    case WinRTTypeKind::Unknown:
      break;
    }

    if (IsFoldedSubNS)
      emitSubNamespaceClose(OS, CurParts.size(), SubParts);

    return Block;
  }
};

static void writeOutputIDL(StringRef OutPath, StringRef Content,
                           bool EmitUtf8Bom) {
  StringRef Parent = sys::path::parent_path(OutPath);
  if (!Parent.empty()) {
    if (std::error_code EC = sys::fs::create_directories(Parent))
      reportError("cannot create output directory '" + Parent +
                  "': " + EC.message());
  }
  std::error_code EC;
  raw_fd_ostream OS(OutPath, EC, sys::fs::OF_None);
  if (EC)
    reportError("cannot open output file '" + OutPath + "': " + EC.message());
  if (EmitUtf8Bom) {
    static const unsigned char Bom[3] = {0xEF, 0xBB, 0xBF};
    OS.write(reinterpret_cast<const char *>(Bom), 3);
  }
  OS.write(Content.data(), Content.size());
  OS.flush();
  if (OS.has_error()) {
    std::error_code WEC = OS.error();
    OS.clear_error();
    reportError("failed writing '" + OutPath + "': " + WEC.message());
  }
  outs() << "Generating " << OutPath << "\n";
}

} // namespace

int llvm_winmdidl_main(int Argc, char **Argv, const ToolContext &TC) {
  (void)TC;
  auto StartTime = std::chrono::steady_clock::now();

  // Expand @response files.
  BumpPtrAllocator Alloc;
  StringSaver Saver(Alloc);
  SmallVector<const char *, 64> ExpandedArgs;
  for (int I = 1; I < Argc; ++I)
    ExpandedArgs.push_back(Argv[I]);
  if (!cl::ExpandResponseFiles(Saver, cl::TokenizeWindowsCommandLine,
                               ExpandedArgs))
    reportError("failed to expand response file");

  WinmdidlOptTable Table;
  unsigned MissingArgIndex = 0, MissingArgCount = 0;
  InputArgList Args =
      Table.ParseArgs(ExpandedArgs, MissingArgIndex, MissingArgCount);

  if (MissingArgCount)
    reportError("missing argument to '" +
                StringRef(Args.getArgString(MissingArgIndex)) + "'");

  if (Args.hasArg(OPT_help)) {
    Table.printHelp(
        outs(),
        "llvm-winmdidl [/nologo] [/supressversioncheck] [/time] "
        "[/nosystemdeclares] [/outdir:<dir>] [/metadata_dir:<dir>] "
        "[/banner:<file>] [/utf8] <WinmdFile>...",
        "Windows Metadata (.winmd) to MIDL 2.0/WinRT IDL Decompiler");
    return 0;
  }

  if (Arg *A = Args.getLastArg(OPT_UNKNOWN))
    reportError("unknown argument '" + A->getAsString(Args) + "'", 1001);

  DecompileOptions Opts;
  if (const Arg *A = Args.getLastArg(OPT_outdir, OPT_outdir_colon))
    Opts.OutDir = A->getValue();
  if (const Arg *A = Args.getLastArg(OPT_version, OPT_version_colon))
    Opts.VersionStr = A->getValue();
  Opts.EmitUtf8Bom = Args.hasArg(OPT_utf8);
  Opts.NoSystemDeclares = Args.hasArg(OPT_nosystemdeclares);

  bool ShowLogo = true;
  if (const Arg *A = Args.getLastArg(OPT_nologo, OPT_banner))
    ShowLogo = (A->getOption().getID() == OPT_banner);
  bool ShowTime = Args.hasArg(OPT_time_opt);

  // Load optional /banner:<file>.
  if (const Arg *A = Args.getLastArg(OPT_banner_colon)) {
    StringRef BannerPath = A->getValue();
    auto Buf = MemoryBuffer::getFile(BannerPath);
    if (!Buf)
      reportError("cannot open banner file '" + BannerPath +
                  "': " + Buf.getError().message());
    StringRef Text = (*Buf)->getBuffer();
    SmallVector<StringRef, 16> Lines;
    Text.split(Lines, '\n');
    // Drop trailing empty line caused by final newline.
    if (!Lines.empty() && Lines.back().empty())
      Lines.pop_back();
    for (StringRef L : Lines) {
      if (L.ends_with("\r"))
        L = L.drop_back(1);
      Opts.BannerLines.push_back(L.str());
    }
  }

  // Accept /reservedTypes:<file> for CLI compatibility (validate file exists).
  if (const Arg *A =
          Args.getLastArg(OPT_reserved_types, OPT_reserved_types_colon)) {
    StringRef ResPath = A->getValue();
    auto Buf = MemoryBuffer::getFile(ResPath);
    if (!Buf)
      reportError("cannot open reserved types file '" + ResPath +
                  "': " + Buf.getError().message());
    WithColor::warning(errs(), "llvm-winmdidl")
        << "/reservedTypes is accepted for compatibility and ignored\n";
  }

  // Load optional /emptyNamespaceFile:<file>.
  std::vector<std::string> EmptyNamespaces;
  if (const Arg *A = Args.getLastArg(OPT_empty_namespace_file,
                                     OPT_empty_namespace_file_colon)) {
    StringRef EmptyPath = A->getValue();
    auto Buf = MemoryBuffer::getFile(EmptyPath);
    if (!Buf)
      reportError("error W1018: Unable to open empty namespace file '" +
                      EmptyPath + "': " + Buf.getError().message(),
                  1018);
    SmallVector<StringRef, 16> Lines;
    (*Buf)->getBuffer().split(Lines, '\n');
    for (StringRef L : Lines) {
      L = L.trim();
      if (!L.empty())
        EmptyNamespaces.push_back(L.str());
    }
  }

  std::vector<std::string> InputFiles;
  for (const Arg *A : Args.filtered(OPT_INPUT)) {
    StringRef Val = A->getValue();
    if ((Val.starts_with("/") || Val.starts_with("-")) && !sys::fs::exists(Val))
      reportError("unknown argument '" + Val + "'");
    InputFiles.push_back(Val.str());
  }

  std::vector<std::string> MetadataDirs;
  for (const Arg *A : Args.filtered(OPT_metadata_dir, OPT_metadata_dir_colon))
    MetadataDirs.push_back(A->getValue());

  // Accept /I <dir> for CLI compatibility.
  for (const Arg *A : Args.filtered(OPT_include_dir, OPT_include_dir_colon))
    (void)A;

  if (InputFiles.empty() && EmptyNamespaces.empty())
    reportError("no input .winmd file specified");

  if (ShowLogo)
    outs() << "LLVM Metadata IDL Generation Utility Version " << Opts.VersionStr
           << "\n";

  // 1. Load reference metadata files from /metadata_dir for type resolution.
  std::vector<std::unique_ptr<MemoryBuffer>> RefBuffers;
  std::vector<WinMDFile> RefWinMDs;
  StringMap<WinRTTypeKind> GlobalTypeKinds;

  for (const std::string &Dir : MetadataDirs) {
    std::vector<std::string> RefPaths;
    collectWinMDDirFiles(Dir, RefPaths);
    for (const std::string &RP : RefPaths) {
      auto Buf = MemoryBuffer::getFile(RP);
      if (!Buf)
        reportError("cannot open reference metadata '" + RP +
                    "': " + Buf.getError().message());
      auto Parsed = parseWinMD(arrayRefFromStringRef((*Buf)->getBuffer()));
      if (!Parsed)
        reportError("invalid reference WinMD '" + RP +
                    "': " + toString(Parsed.takeError()));
      RefBuffers.push_back(std::move(*Buf));
      RefWinMDs.push_back(std::move(*Parsed));
    }
  }

  for (const WinMDFile &RF : RefWinMDs) {
    FileIndex RefIdx(RF);
    for (uint32_t TDIdx = 1; TDIdx <= RF.Tables.TypeDefs.size(); ++TDIdx) {
      WinRTTypeKind K = RefIdx.classifyTypeDef(TDIdx);
      if (K == WinRTTypeKind::Unknown)
        continue;
      const auto &TD = RF.Tables.TypeDefs[TDIdx - 1];
      std::string Full =
          makeFullName(RF.getString(TD.TypeNamespace), RF.getString(TD.TypeName));
      GlobalTypeKinds[Full] = K;
    }
  }

  // 2. Load and parse input .winmd files.
  std::vector<std::unique_ptr<MemoryBuffer>> InputBuffers;
  std::vector<WinMDFile> InputWinMDs;
  InputBuffers.reserve(InputFiles.size());
  InputWinMDs.reserve(InputFiles.size());

  for (const std::string &Path : InputFiles) {
    auto Buf = MemoryBuffer::getFile(Path);
    if (!Buf)
      reportError("cannot open input file '" + Path +
                  "': " + Buf.getError().message());
    auto Parsed = parseWinMD(arrayRefFromStringRef((*Buf)->getBuffer()));
    if (!Parsed)
      reportError("invalid WinMD file '" + Path +
                  "': " + toString(Parsed.takeError()));
    InputBuffers.push_back(std::move(*Buf));
    InputWinMDs.push_back(std::move(*Parsed));
  }

  // 3. Index input files and group TypeDefs by namespace.
  std::vector<std::unique_ptr<FileIndex>> InputIndices;
  InputIndices.reserve(InputWinMDs.size());
  std::map<std::string, std::vector<TypeDefItem>> NamespaceGroups;
  StringSet<> EmittedNamespaces;

  for (const WinMDFile &InF : InputWinMDs) {
    InputIndices.push_back(std::make_unique<FileIndex>(InF));
    const FileIndex *Idx = InputIndices.back().get();
    for (uint32_t TDIdx = 1; TDIdx <= InF.Tables.TypeDefs.size(); ++TDIdx) {
      WinRTTypeKind K = Idx->classifyTypeDef(TDIdx);
      if (K == WinRTTypeKind::Unknown)
        continue;
      const auto &TD = InF.Tables.TypeDefs[TDIdx - 1];
      StringRef NS = InF.getString(TD.TypeNamespace);
      StringRef RawName = InF.getString(TD.TypeName);
      if (NS.empty())
        continue;
      std::string Full = makeFullName(NS, RawName);
      GlobalTypeKinds[Full] = K;

      if (isSkippedBuiltInType(NS, RawName))
        continue;

      TypeDefItem Item;
      Item.Idx = Idx;
      Item.TDIdx = TDIdx;
      Item.Kind = K;
      Item.Namespace = NS.str();
      Item.RawName = RawName.str();
      Item.ShortName = stripGenericArity(RawName).str();

      // Fold concrete Windows.Foundation.Collections types (IPropertySet,
      // PropertySet, StringMap, ValueSet) into Windows.Foundation.idl.
      std::string TargetNS = (NS == "Windows.Foundation.Collections")
                                 ? "Windows.Foundation"
                                 : NS.str();
      NamespaceGroups[TargetNS].push_back(std::move(Item));
      EmittedNamespaces.insert(TargetNS);
    }
  }

  // Ensure output directory exists.
  if (!Opts.OutDir.empty() && Opts.OutDir != ".") {
    if (std::error_code EC = sys::fs::create_directories(Opts.OutDir))
      reportError("cannot create output directory '" + Opts.OutDir +
                  "': " + EC.message());
  }

  // 4. Emit one <Namespace>.idl per namespace.
  for (const auto &KV : NamespaceGroups) {
    const std::string &NS = KV.first;
    NamespaceEmitter Emitter(NS, KV.second, GlobalTypeKinds, EmittedNamespaces,
                             Opts);
    std::string Content = Emitter.emit();
    SmallString<256> OutPath(Opts.OutDir);
    sys::path::append(OutPath, NS + ".idl");
    writeOutputIDL(OutPath, Content, Opts.EmitUtf8Bom);
  }

  // 5. Emit empty namespace stub files if /emptyNamespaceFile was given.
  for (const std::string &EmptyNS : EmptyNamespaces) {
    SmallVector<StringRef, 8> Parts;
    StringRef(EmptyNS).split(Parts, '.', /*MaxSplit=*/-1, /*KeepEmpty=*/false);
    std::string Content;
    raw_string_ostream OS(Content);
    OS << "/* THIS FILE INTENTIONALLY LEFT EMPTY */\r\n";
    OS << "/* WinRTExperimentalAPI */\r\n";
    emitNamespaceOpen(OS, Parts);
    std::string Ind(Parts.size() * 4, ' ');
    OS << Ind << "cpp_quote(\"/* THIS FILE INTENTIONALLY LEFT EMPTY */\")\r\n";
    OS << Ind << "cpp_quote(\"/* WinRTExperimentalAPI */\")\r\n";
    emitNamespaceClose(OS, Parts);
    SmallString<256> OutPath(Opts.OutDir);
    sys::path::append(OutPath, EmptyNS + ".idl");
    writeOutputIDL(OutPath, Content, Opts.EmitUtf8Bom);
  }

  if (ShowTime) {
    auto EndTime = std::chrono::steady_clock::now();
    double Secs = std::chrono::duration<double>(EndTime - StartTime).count();
    outs() << "Total Execution time: " << format("%.3f", Secs) << "s\n";
  }

  return 0;
}
