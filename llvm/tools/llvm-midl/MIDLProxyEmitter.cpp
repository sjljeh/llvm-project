//===- MIDLProxyEmitter.cpp - COM proxy/stub & RPC stub C emitter ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MIDLAST.h"

#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/raw_ostream.h"

#include <cctype>
#include <set>

using namespace llvm;
using namespace llvm::midl;

namespace {

// Standard NDR simple type format characters (from rpcndr.h / DCE NDR).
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
  FC_RP = 0x11,
  FC_UP = 0x12,
  FC_C_WSTRING = 0x25,
  FC_BIND_PRIMITIVE = 0x32,
  FC_AUTO_HANDLE = 0x33,
  FC_END = 0x5B,
  FC_PAD = 0x5C,
};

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

static uint8_t mapNdrBaseType(const TypeRef &T) {
  StringRef B = T.BaseName;
  if (B == "byte" || B == "BYTE" || B == "UInt8" || B == "boolean" ||
      B == "Boolean")
    return FC_BYTE;
  if (B == "char" || B == "CHAR" || B == "Int8")
    return FC_CHAR;
  if (B == "wchar_t" || B == "WCHAR" || B == "Char")
    return FC_WCHAR;
  if (B == "short" || B == "INT16" || B == "Int16")
    return T.IsUnsigned ? FC_USHORT : FC_SHORT;
  if (B == "WORD" || B == "USHORT" || B == "UINT16" || B == "UInt16")
    return FC_USHORT;
  if (B == "float" || B == "FLOAT" || B == "Single")
    return FC_FLOAT;
  if (B == "double" || B == "DOUBLE" || B == "Double")
    return FC_DOUBLE;
  if (B == "hyper" || B == "__int64" || B == "long long" || B == "INT64" ||
      B == "UINT64" || B == "Int64" || B == "UInt64")
    return FC_HYPER;
  if (B == "ULONG" || B == "DWORD" || B == "UINT" || B == "UINT32" ||
      B == "UInt32")
    return FC_ULONG;
  return T.IsUnsigned ? FC_ULONG : FC_LONG;
}

struct NdrFormatBuilder {
  std::vector<uint8_t> TypeFmt;
  std::vector<uint8_t> ProcFmt;
  uint32_t PtrSize = 8;

  explicit NdrFormatBuilder(uint32_t PtrSize) : PtrSize(PtrSize) {
    // Type format string always begins with 2-byte zero pad (offset 0..1).
    TypeFmt.push_back(0x00);
    TypeFmt.push_back(0x00);
  }

  uint16_t addSimplePointerType(uint8_t PointeeFC, bool IsString) {
    uint16_t Off = static_cast<uint16_t>(TypeFmt.size());
    if (IsString) {
      TypeFmt.push_back(FC_RP);
      TypeFmt.push_back(0x08); // FC_SIMPLE_POINTER
      TypeFmt.push_back(FC_C_WSTRING);
      TypeFmt.push_back(FC_PAD);
    } else {
      TypeFmt.push_back(FC_RP);
      TypeFmt.push_back(0x0C); // FC_SIMPLE_POINTER | FC_ALLOCED_ON_STACK
      TypeFmt.push_back(PointeeFC);
      TypeFmt.push_back(FC_PAD);
    }
    return Off;
  }

  void pushU16(std::vector<uint8_t> &Buf, uint16_t V) {
    Buf.push_back(static_cast<uint8_t>(V & 0xFF));
    Buf.push_back(static_cast<uint8_t>((V >> 8) & 0xFF));
  }
  void pushU32(std::vector<uint8_t> &Buf, uint32_t V) {
    Buf.push_back(static_cast<uint8_t>(V & 0xFF));
    Buf.push_back(static_cast<uint8_t>((V >> 8) & 0xFF));
    Buf.push_back(static_cast<uint8_t>((V >> 16) & 0xFF));
    Buf.push_back(static_cast<uint8_t>((V >> 24) & 0xFF));
  }

  /// Append an Oicf/Oi2 procedure descriptor and return its starting offset.
  uint16_t addProc(uint16_t ProcNum, const MethodDecl &M, bool IsObject,
                   bool Robust) {
    uint16_t StartOff = static_cast<uint16_t>(ProcFmt.size());

    // Check if an explicit primitive handle_t parameter is present (RPC).
    int ExplicitHandleParamIdx = -1;
    if (!IsObject) {
      for (size_t I = 0; I < M.Params.size(); ++I) {
        if (M.Params[I].Type.BaseName == "handle_t") {
          ExplicitHandleParamIdx = static_cast<int>(I);
          break;
        }
      }
    }

    bool HasReturn =
        !M.ReturnType.BaseName.empty() && M.ReturnType.BaseName != "void";

    // Count marshaled params (excluding explicit handle_t).
    uint8_t ParamCount = 0;
    for (size_t I = 0; I < M.Params.size(); ++I)
      if (static_cast<int>(I) != ExplicitHandleParamIdx)
        ++ParamCount;
    if (HasReturn)
      ++ParamCount;

    uint16_t StackSize = static_cast<uint16_t>(
        (IsObject ? PtrSize : 0) + M.Params.size() * PtrSize +
        (HasReturn ? PtrSize : 0));

    // Oi header
    ProcFmt.push_back(IsObject ? FC_AUTO_HANDLE
                               : (ExplicitHandleParamIdx >= 0 ? 0x00
                                                              : FC_AUTO_HANDLE));
    ProcFmt.push_back(IsObject ? 0x6C : 0x48); // Old Flags (object vs rpc)
    pushU32(ProcFmt, 0);                       // RpcFlags
    pushU16(ProcFmt, ProcNum);                 // ProcNum
    pushU16(ProcFmt, StackSize);               // StackSize

    // Explicit handle descriptor if present
    if (!IsObject && ExplicitHandleParamIdx >= 0) {
      ProcFmt.push_back(FC_BIND_PRIMITIVE);
      ProcFmt.push_back(0x00);
      pushU16(ProcFmt, static_cast<uint16_t>(ExplicitHandleParamIdx * PtrSize));
    }

    // Client / Server buffer size hints
    pushU16(ProcFmt, static_cast<uint16_t>(8 * (M.Params.size() + 1)));
    pushU16(ProcFmt, 8);

    // Oi2 flags: bit 2 = has return, bit 6 = has ext (robust)
    uint8_t Oi2Flags = (HasReturn ? 0x04 : 0x00) | (Robust ? 0x40 : 0x00);
    ProcFmt.push_back(Oi2Flags);
    ProcFmt.push_back(ParamCount);

    // Robust extension header (10 bytes on 64-bit, 8 bytes on 32-bit)
    if (Robust) {
      uint8_t ExtSize = (PtrSize == 8) ? 10 : 8;
      ProcFmt.push_back(ExtSize);
      ProcFmt.push_back(0x01); // new corr desc
      pushU16(ProcFmt, 0);     // client corr hint
      pushU16(ProcFmt, 0);     // server corr hint
      pushU16(ProcFmt, 0);     // notify index
      if (PtrSize == 8)
        pushU16(ProcFmt, 0);   // float arg mask
    }

    // Parameter descriptors (6 bytes each)
    uint16_t CurStackOff = IsObject ? static_cast<uint16_t>(PtrSize) : 0;
    for (size_t I = 0; I < M.Params.size(); ++I) {
      const auto &P = M.Params[I];
      if (static_cast<int>(I) == ExplicitHandleParamIdx) {
        CurStackOff += static_cast<uint16_t>(PtrSize);
        continue;
      }
      bool IsIn = P.Attrs.has("in") || !P.Attrs.has("out");
      bool IsOut = P.Attrs.has("out");
      bool IsRetval = P.Attrs.has("retval");
      uint16_t PFlags = 0;
      if (IsIn)
        PFlags |= 0x0008; // MustSize / In
      if (IsOut)
        PFlags |= 0x0010; // Out
      if (IsRetval)
        PFlags |= 0x0020; // IsReturn

      if (P.Type.PointerDepth > 0) {
        uint16_t TypeOff =
            addSimplePointerType(mapNdrBaseType(P.Type), P.Attrs.has("string"));
        PFlags |= 0x0100; // IsSimpleRef
        pushU16(ProcFmt, PFlags);
        pushU16(ProcFmt, CurStackOff);
        pushU16(ProcFmt, TypeOff);
      } else {
        PFlags |= 0x0048; // IsBaseType | IsIn
        pushU16(ProcFmt, PFlags);
        pushU16(ProcFmt, CurStackOff);
        ProcFmt.push_back(mapNdrBaseType(P.Type));
        ProcFmt.push_back(0x00);
      }
      CurStackOff += static_cast<uint16_t>(PtrSize);
    }

    if (HasReturn) {
      // Return value descriptor: IsOut | IsReturn | IsBaseType (0x0070)
      pushU16(ProcFmt, 0x0070);
      pushU16(ProcFmt, CurStackOff);
      ProcFmt.push_back(mapNdrBaseType(M.ReturnType));
      ProcFmt.push_back(0x00);
    }

    return StartOff;
  }

  void finalize() {
    TypeFmt.push_back(0x00);
    ProcFmt.push_back(0x00);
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

static uint32_t countVtblMethods(const InterfaceDecl &Itf) {
  uint32_t Count = 0;
  for (const auto &M : Itf.Methods)
    if (!M.Attrs.has("call_as"))
      ++Count;
  return Count;
}

static uint32_t countInheritedSlots(const MIDLUnit &Unit, StringRef BaseName,
                                    std::set<std::string> &Visited) {
  if (BaseName.empty() || !Visited.insert(BaseName.str()).second)
    return 0;
  if (BaseName == "IUnknown")
    return 3;
  if (BaseName == "IDispatch")
    return 7;
  if (BaseName == "IInspectable")
    return 6;
  if (const InterfaceDecl *Parent = Unit.findInterface(BaseName))
    return countInheritedSlots(Unit, Parent->BaseName, Visited) +
           countVtblMethods(*Parent);
  return 3;
}

static std::string formatRpcSyntaxGuid(const Guid &G) {
  return formatv(
             "{{0x{0:x-8},0x{1:x-4},0x{2:x-4},"
             "{{0x{3:x-2},0x{4:x-2},0x{5:x-2},0x{6:x-2},"
             "0x{7:x-2},0x{8:x-2},0x{9:x-2},0x{10:x-2}",
             G.Data1, G.Data2, G.Data3, G.Data4[0], G.Data4[1], G.Data4[2],
             G.Data4[3], G.Data4[4], G.Data4[5], G.Data4[6], G.Data4[7])
             .str() +
         "}}";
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

  NdrFormatBuilder Ndr(PtrSize);
  struct IfaceNdrInfo {
    const InterfaceDecl *Itf;
    uint32_t BaseSlots;
    uint32_t TotalSlots;
    std::vector<uint16_t> FormatOffsets;
    std::vector<const MethodDecl *> VtblMethods;
  };
  std::vector<IfaceNdrInfo> Infos;

  for (const InterfaceDecl *Itf : ProxyIfaces) {
    std::set<std::string> Visited;
    uint32_t BaseSlots = countInheritedSlots(
        Unit, Itf->BaseName.empty() ? "IUnknown" : Itf->BaseName, Visited);
    std::vector<const MethodDecl *> VtblMethods;
    for (const auto &M : Itf->Methods)
      if (!M.Attrs.has("call_as"))
        VtblMethods.push_back(&M);

    IfaceNdrInfo Info{Itf, BaseSlots,
                      BaseSlots + static_cast<uint32_t>(VtblMethods.size()),
                      {}, VtblMethods};
    for (uint32_t S = 0; S < BaseSlots; ++S)
      Info.FormatOffsets.push_back(0xFFFFu);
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
      } else {
        uint16_t Off = Ndr.addProc(static_cast<uint16_t>(BaseSlots + MIdx),
                                   *RemoteM, /*IsObject=*/true, Opts.Robust);
        Info.FormatOffsets.push_back(Off);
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

  OS << "#define TYPE_FORMAT_STRING_SIZE   " << Ndr.TypeFmt.size() << "\n";
  OS << "#define PROC_FORMAT_STRING_SIZE   " << Ndr.ProcFmt.size() << "\n";
  OS << "#define EXPR_FORMAT_STRING_SIZE   1\n\n";

  OS << "typedef struct _" << CStem << "_MIDL_TYPE_FORMAT_STRING\n{\n";
  OS << "    short          Pad;\n";
  OS << "    unsigned char  Format[ TYPE_FORMAT_STRING_SIZE ];\n";
  OS << "} " << CStem << "_MIDL_TYPE_FORMAT_STRING;\n\n";

  OS << "typedef struct _" << CStem << "_MIDL_PROC_FORMAT_STRING\n{\n";
  OS << "    short          Pad;\n";
  OS << "    unsigned char  Format[ PROC_FORMAT_STRING_SIZE ];\n";
  OS << "} " << CStem << "_MIDL_PROC_FORMAT_STRING;\n\n";

  OS << "typedef struct _" << CStem << "_MIDL_EXPR_FORMAT_STRING\n{\n";
  OS << "    long           Pad;\n";
  OS << "    unsigned char  Format[ EXPR_FORMAT_STRING_SIZE ];\n";
  OS << "} " << CStem << "_MIDL_EXPR_FORMAT_STRING;\n\n";

  OS << "extern const " << CStem << "_MIDL_TYPE_FORMAT_STRING " << CStem
     << "__MIDL_TypeFormatString;\n";
  OS << "extern const " << CStem << "_MIDL_PROC_FORMAT_STRING " << CStem
     << "__MIDL_ProcFormatString;\n";
  OS << "extern const " << CStem << "_MIDL_EXPR_FORMAT_STRING " << CStem
     << "__MIDL_ExprFormatString;\n\n";

  OS << "extern const MIDL_STUB_DESC Object_StubDesc;\n\n";

  // Forward declarations & per-interface proxy/stub descriptors.
  for (const auto &Info : Infos) {
    StringRef Name = Info.Itf->Name;
    OS << "static const unsigned short " << Name
       << "_FormatStringOffsetTable[] =\n{\n";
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
    OS << "};\n\n";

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
      else if (Info.FormatOffsets[S] == 0xFFFFu)
        OS << "0 /* local: " << Name << "::"
           << Info.VtblMethods[S - Info.BaseSlots]->getEffectiveName() << " */";
      else
        OS << "(void *) (INT_PTR) -1 /* " << Name << "::"
           << Info.VtblMethods[S - Info.BaseSlots]->getEffectiveName() << " */";
    }
    OS << "\n};\n\n";

    OS << "static const PRPC_STUB_FUNCTION " << Name << "_table[] =\n{\n";
    for (uint32_t S = 3; S < Info.TotalSlots; ++S) {
      OS << "    NdrStubCall2";
      if (S + 1 < Info.TotalSlots)
        OS << ",";
      OS << "\n";
    }
    if (Info.TotalSlots <= 3)
      OS << "    0\n";
    OS << "};\n\n";

    OS << "CInterfaceStubVtbl _" << Name << "StubVtbl =\n{\n";
    OS << "    &IID_" << Name << ",\n";
    OS << "    &" << Name << "_ServerInfo,\n";
    OS << "    " << Info.TotalSlots << ",\n";
    OS << "    &" << Name << "_table[-3],\n";
    OS << "    CStdStubBuffer_METHODS\n};\n\n";
  }

  OS << "static const MIDL_STUB_DESC Object_StubDesc =\n{\n";
  OS << "    0,\n";
  OS << "    NdrOleAllocate,\n";
  OS << "    NdrOleFree,\n";
  OS << "    0,\n    0,\n    0,\n    0,\n    0,\n";
  OS << "    " << CStem << "__MIDL_TypeFormatString.Format,\n";
  OS << "    1, /* -error bounds_check flag */\n";
  OS << "    0x50002, /* Ndr library version */\n";
  OS << "    0,\n    0x8010274, /* MIDL Version */\n";
  OS << "    0,\n    0,\n";
  OS << "    0, /* notify & notify_flag routine table */\n";
  OS << "    0x1, /* MIDL flag */\n";
  OS << "    0, /* cs routines */\n";
  OS << "    0, /* proxy/server info */\n";
  OS << "    0\n};\n\n";

  // Format string tables
  OS << "static const " << CStem << "_MIDL_PROC_FORMAT_STRING " << CStem
     << "__MIDL_ProcFormatString =\n{\n    0,\n    {\n";
  emitByteArray(OS, Ndr.ProcFmt);
  OS << "    }\n};\n\n";

  OS << "static const " << CStem << "_MIDL_TYPE_FORMAT_STRING " << CStem
     << "__MIDL_TypeFormatString =\n{\n    0,\n    {\n";
  emitByteArray(OS, Ndr.TypeFmt);
  OS << "    }\n};\n\n";

  OS << "static const " << CStem << "_MIDL_EXPR_FORMAT_STRING " << CStem
     << "__MIDL_ExprFormatString =\n{\n    0,\n    { 0x00 }\n};\n\n";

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
    if (Info.Itf->BaseName == "IDispatch")
      OS << "    &IID_IDispatch,\n";
    else
      OS << "    0,\n";
  }
  OS << "    0\n};\n\n";

  OS << "const ExtendedProxyFileInfo " << CStem << "_ProxyFileInfo =\n{\n";
  OS << "    (PCInterfaceProxyVtblList *) & _" << CStem
     << "_ProxyVtblList,\n";
  OS << "    (PCInterfaceStubVtblList *) & _" << CStem << "_StubVtblList,\n";
  OS << "    (const PCInterfaceName * ) & _" << CStem
     << "_InterfaceNamesList,\n";
  OS << "    (const IID ** ) & _" << CStem << "_BaseIIDList,\n";
  OS << "    0,\n";
  OS << "    0,\n";
  OS << "    " << Infos.size() << ", /* table of [async_uuid] interfaces */\n";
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

  NdrFormatBuilder Ndr(PtrSize);
  struct RpcIfaceData {
    const InterfaceDecl *Itf;
    std::vector<uint16_t> ProcOffsets;
  };
  std::vector<RpcIfaceData> RpcIfaces;
  for (const auto &Itf : Unit.Interfaces) {
    if (Itf.IsImported || Itf.IsForwardDecl || Itf.isObjectInterface())
      continue;
    RpcIfaceData D{&Itf, {}};
    for (uint32_t M = 0; M < Itf.Methods.size(); ++M) {
      D.ProcOffsets.push_back(Ndr.addProc(static_cast<uint16_t>(M),
                                          Itf.Methods[M], /*IsObject=*/false,
                                          Opts.Robust));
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
  OS << "#include <string.h>\n";
  OS << "#include \"" << HeaderFilename << "\"\n\n";

  OS << "#define TYPE_FORMAT_STRING_SIZE   " << Ndr.TypeFmt.size() << "\n";
  OS << "#define PROC_FORMAT_STRING_SIZE   " << Ndr.ProcFmt.size() << "\n\n";

  OS << "typedef struct _" << CStem << "_MIDL_TYPE_FORMAT_STRING\n{\n";
  OS << "    short          Pad;\n";
  OS << "    unsigned char  Format[ TYPE_FORMAT_STRING_SIZE ];\n";
  OS << "} " << CStem << "_MIDL_TYPE_FORMAT_STRING;\n\n";

  OS << "typedef struct _" << CStem << "_MIDL_PROC_FORMAT_STRING\n{\n";
  OS << "    short          Pad;\n";
  OS << "    unsigned char  Format[ PROC_FORMAT_STRING_SIZE ];\n";
  OS << "} " << CStem << "_MIDL_PROC_FORMAT_STRING;\n\n";

  OS << "extern const " << CStem << "_MIDL_TYPE_FORMAT_STRING " << CStem
     << "__MIDL_TypeFormatString;\n";
  OS << "extern const " << CStem << "_MIDL_PROC_FORMAT_STRING " << CStem
     << "__MIDL_ProcFormatString;\n\n";

  for (const auto &D : RpcIfaces) {
    const auto &Itf = *D.Itf;
    Guid G = Itf.Attrs.getUuid().value_or(Guid{});
    auto [Maj, Min] = Itf.Attrs.getVersion();

    OS << "static const RPC_CLIENT_INTERFACE " << Itf.Name
       << "___RpcClientInterface =\n{\n";
    OS << "    sizeof(RPC_CLIENT_INTERFACE),\n";
    OS << "    {" << formatRpcSyntaxGuid(G) << ",{" << Maj << "," << Min
       << "}},\n";
    OS << "    {{0x8A885D04,0x1CEB,0x11C9,{0x9F,0xE8,0x08,0x00,0x2B,0x10,0x48,0x60}},{2,0}},\n";
    OS << "    0,\n    0,\n    0,\n    0,\n    0,\n    0x00000000\n};\n";
    OS << "RPC_IF_HANDLE " << Itf.Name << "_v" << Maj << "_" << Min
       << "_c_ifspec = (RPC_IF_HANDLE)& " << Itf.Name
       << "___RpcClientInterface;\n\n";
    OS << "extern const MIDL_STUB_DESC " << Itf.Name << "_StubDesc;\n\n";

    for (size_t MIdx = 0; MIdx < Itf.Methods.size(); ++MIdx) {
      const auto &M = Itf.Methods[MIdx];
      bool IsVoid = M.ReturnType.BaseName == "void";
      OS << M.ReturnType.toCType() << " " << M.Name << "(";
      if (M.Params.empty()) {
        OS << "void";
      } else {
        for (size_t I = 0; I < M.Params.size(); ++I) {
          if (I > 0)
            OS << ", ";
          OS << M.Params[I].Type.toCType() << " " << M.Params[I].Name;
        }
      }
      OS << ")\n{\n";
      if (!IsVoid)
        OS << "    CLIENT_CALL_RETURN _RetVal;\n    _RetVal = ";
      else
        OS << "    ";
      OS << "NdrClientCall2(\n";
      OS << "        ( PMIDL_STUB_DESC )&" << Itf.Name << "_StubDesc,\n";
      OS << "        ( PFORMAT_STRING )&" << CStem
         << "__MIDL_ProcFormatString.Format[" << D.ProcOffsets[MIdx] << "]";
      for (const auto &P : M.Params)
        OS << ",\n        " << P.Name;
      OS << ");\n";
      if (!IsVoid)
        OS << "    return ( " << M.ReturnType.toCType()
           << " )_RetVal.Simple;\n";
      OS << "}\n\n";
    }

    OS << "static const MIDL_STUB_DESC " << Itf.Name << "_StubDesc =\n{\n";
    OS << "    (void *)& " << Itf.Name << "___RpcClientInterface,\n";
    OS << "    MIDL_user_allocate,\n";
    OS << "    MIDL_user_free,\n";
    OS << "    0,\n    0,\n    0,\n    0,\n    0,\n";
    OS << "    " << CStem << "__MIDL_TypeFormatString.Format,\n";
    OS << "    1,\n    0x50002,\n    0,\n    0x8010274,\n    0,\n    0,\n    0,\n";
    OS << "    0x1,\n    0,\n    0,\n    0\n};\n\n";
  }

  OS << "static const " << CStem << "_MIDL_PROC_FORMAT_STRING " << CStem
     << "__MIDL_ProcFormatString =\n{\n    0,\n    {\n";
  emitByteArray(OS, Ndr.ProcFmt);
  OS << "    }\n};\n\n";

  OS << "static const " << CStem << "_MIDL_TYPE_FORMAT_STRING " << CStem
     << "__MIDL_TypeFormatString =\n{\n    0,\n    {\n";
  emitByteArray(OS, Ndr.TypeFmt);
  OS << "    }\n};\n\n";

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

  NdrFormatBuilder Ndr(PtrSize);
  struct RpcIfaceData {
    const InterfaceDecl *Itf;
    std::vector<uint16_t> ProcOffsets;
  };
  std::vector<RpcIfaceData> RpcIfaces;
  for (const auto &Itf : Unit.Interfaces) {
    if (Itf.IsImported || Itf.IsForwardDecl || Itf.isObjectInterface())
      continue;
    RpcIfaceData D{&Itf, {}};
    for (uint32_t M = 0; M < Itf.Methods.size(); ++M) {
      D.ProcOffsets.push_back(Ndr.addProc(static_cast<uint16_t>(M),
                                          Itf.Methods[M], /*IsObject=*/false,
                                          Opts.Robust));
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
  OS << "#include <string.h>\n";
  OS << "#include \"" << HeaderFilename << "\"\n\n";

  OS << "#define TYPE_FORMAT_STRING_SIZE   " << Ndr.TypeFmt.size() << "\n";
  OS << "#define PROC_FORMAT_STRING_SIZE   " << Ndr.ProcFmt.size() << "\n\n";

  OS << "typedef struct _" << CStem << "_MIDL_TYPE_FORMAT_STRING\n{\n";
  OS << "    short          Pad;\n";
  OS << "    unsigned char  Format[ TYPE_FORMAT_STRING_SIZE ];\n";
  OS << "} " << CStem << "_MIDL_TYPE_FORMAT_STRING;\n\n";

  OS << "typedef struct _" << CStem << "_MIDL_PROC_FORMAT_STRING\n{\n";
  OS << "    short          Pad;\n";
  OS << "    unsigned char  Format[ PROC_FORMAT_STRING_SIZE ];\n";
  OS << "} " << CStem << "_MIDL_PROC_FORMAT_STRING;\n\n";

  OS << "extern const " << CStem << "_MIDL_TYPE_FORMAT_STRING " << CStem
     << "__MIDL_TypeFormatString;\n";
  OS << "extern const " << CStem << "_MIDL_PROC_FORMAT_STRING " << CStem
     << "__MIDL_ProcFormatString;\n\n";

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
    OS << "    {" << formatRpcSyntaxGuid(G) << ",{" << Maj << "," << Min
       << "}},\n";
    OS << "    {{0x8A885D04,0x1CEB,0x11C9,{0x9F,0xE8,0x08,0x00,0x2B,0x10,0x48,0x60}},{2,0}},\n";
    OS << "    (RPC_DISPATCH_TABLE*)&" << Itf.Name << "_v" << Maj << "_" << Min
       << "_DispatchTable,\n";
    OS << "    0,\n    0,\n    0,\n";
    OS << "    &" << Itf.Name << "_ServerInfo,\n";
    OS << "    0x04000000\n};\n";
    OS << "RPC_IF_HANDLE " << Itf.Name << "_v" << Maj << "_" << Min
       << "_s_ifspec = (RPC_IF_HANDLE)& " << Itf.Name
       << "___RpcServerInterface;\n\n";

    OS << "static const MIDL_STUB_DESC " << Itf.Name << "_StubDesc =\n{\n";
    OS << "    (void *)& " << Itf.Name << "___RpcServerInterface,\n";
    OS << "    MIDL_user_allocate,\n";
    OS << "    MIDL_user_free,\n";
    OS << "    0,\n    0,\n    0,\n    0,\n    0,\n";
    OS << "    " << CStem << "__MIDL_TypeFormatString.Format,\n";
    OS << "    1,\n    0x50002,\n    0,\n    0x8010274,\n    0,\n    0,\n    0,\n";
    OS << "    0x1,\n    0,\n    0,\n    0\n};\n\n";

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

    OS << "static const MIDL_SERVER_INFO " << Itf.Name << "_ServerInfo =\n{\n";
    OS << "    &" << Itf.Name << "_StubDesc,\n";
    OS << "    " << Itf.Name << "_ServerRoutineTable,\n";
    OS << "    " << CStem << "__MIDL_ProcFormatString.Format,\n";
    OS << "    " << Itf.Name << "_FormatStringOffsetTable,\n";
    OS << "    0,\n    0,\n    0,\n    0\n};\n\n";

    OS << "static const RPC_DISPATCH_FUNCTION " << Itf.Name << "_table[] =\n{\n";
    for (size_t I = 0; I < Itf.Methods.size(); ++I)
      OS << "    NdrServerCall2,\n";
    OS << "    0\n};\n\n";

    OS << "const RPC_DISPATCH_TABLE " << Itf.Name << "_v" << Maj << "_" << Min
       << "_DispatchTable =\n{\n";
    OS << "    " << Itf.Methods.size() << ",\n";
    OS << "    (RPC_DISPATCH_FUNCTION*)" << Itf.Name << "_table\n};\n\n";
  }

  OS << "static const " << CStem << "_MIDL_PROC_FORMAT_STRING " << CStem
     << "__MIDL_ProcFormatString =\n{\n    0,\n    {\n";
  emitByteArray(OS, Ndr.ProcFmt);
  OS << "    }\n};\n\n";

  OS << "static const " << CStem << "_MIDL_TYPE_FORMAT_STRING " << CStem
     << "__MIDL_TypeFormatString =\n{\n    0,\n    {\n";
  emitByteArray(OS, Ndr.TypeFmt);
  OS << "    }\n};\n\n";

  OS << "#endif /* defined(" << ArchGuard << ") */\n";
  return Buf;
}
