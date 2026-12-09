//===- MIDLHeaderEmitter.cpp - C/C++ header and _i.c emitter --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MIDLAST.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include <cctype>
#include <set>

using namespace llvm;
using namespace llvm::midl;

namespace {

static std::string sanitizeGuard(StringRef S) {
  std::string Out;
  Out.reserve(S.size());
  for (char C : S) {
    if (std::isalnum(static_cast<unsigned char>(C)))
      Out.push_back(C);
    else
      Out.push_back('_');
  }
  return Out;
}

static std::string mangleWinRTName(StringRef Namespace, StringRef Name,
                                   bool NsPrefix) {
  std::string Out = "__x_";
  if (NsPrefix)
    Out += "ABI_C";
  if (!Namespace.empty()) {
    for (char C : Namespace) {
      if (C == '.')
        Out += "_C";
      else
        Out.push_back(C);
    }
    Out += "_C";
  }
  Out += Name.str();
  return Out;
}

static std::string flatWinRTName(StringRef Namespace, StringRef Name) {
  std::string Out;
  if (!Namespace.empty()) {
    for (char C : Namespace)
      Out.push_back(C == '.' ? '_' : C);
    Out.push_back('_');
  }
  Out += Name.str();
  return Out;
}

static SmallVector<StringRef, 4> splitNamespace(StringRef NS) {
  SmallVector<StringRef, 4> Parts;
  if (!NS.empty())
    NS.split(Parts, '.', /*MaxSplit=*/-1, /*KeepEmpty=*/false);
  return Parts;
}

static void openNamespaces(raw_ostream &OS, StringRef NS, bool NsPrefix) {
  if (NsPrefix)
    OS << "namespace ABI {\n";
  for (StringRef Part : splitNamespace(NS))
    OS << "namespace " << Part << " {\n";
}

static void closeNamespaces(raw_ostream &OS, StringRef NS, bool NsPrefix) {
  auto Parts = splitNamespace(NS);
  for (auto It = Parts.rbegin(); It != Parts.rend(); ++It)
    OS << "} /* " << *It << " */\n";
  if (NsPrefix)
    OS << "} /* ABI */\n";
}

static std::string cppQualifiedName(StringRef NS, StringRef Name,
                                    bool NsPrefix) {
  std::string Out;
  if (NsPrefix)
    Out += "ABI::";
  for (StringRef Part : splitNamespace(NS)) {
    Out += Part.str();
    Out += "::";
  }
  Out += Name.str();
  return Out;
}

static std::string formatParamAttrComment(const AttributeList &Attrs) {
  if (Attrs.Items.empty())
    return "";
  std::string Out = "/* ";
  for (const auto &A : Attrs.Items)
    Out += "[" + A.Name + "]";
  Out += " */ ";
  return Out;
}

static void emitGuidDecl(raw_ostream &OS, StringRef Type, StringRef SymName,
                         const std::optional<Guid> &G, bool DefineGuids) {
  if (DefineGuids && G) {
    OS << "EXTERN_C __declspec(selectany) const " << Type << " " << SymName
       << " = {"
       << formatv("0x{0:x-8},0x{1:x-4},0x{2:x-4},"
                  "{{0x{3:x-2},0x{4:x-2},0x{5:x-2},0x{6:x-2},"
                  "0x{7:x-2},0x{8:x-2},0x{9:x-2},0x{10:x-2}",
                  G->Data1, G->Data2, G->Data3, G->Data4[0], G->Data4[1],
                  G->Data4[2], G->Data4[3], G->Data4[4], G->Data4[5],
                  G->Data4[6], G->Data4[7])
       << "}};\n";
  } else {
    OS << "EXTERN_C const " << Type << " " << SymName << ";\n";
  }
}

struct VtblEntry {
  std::string OwnerInterface;
  std::string ReturnType;
  std::string MethodName;
  SmallVector<std::pair<std::string, std::string>, 6> Params; // (type, name)
};

static void collectInheritedVtbl(const MIDLUnit &Unit, StringRef BaseName,
                                 std::vector<VtblEntry> &Out,
                                 std::set<std::string> &Visited) {
  if (BaseName.empty() || !Visited.insert(BaseName.str()).second)
    return;

  if (BaseName == "IUnknown") {
    Out.push_back({"IUnknown", "HRESULT", "QueryInterface",
                   {{"REFIID", "riid"}, {"void **", "ppvObject"}}});
    Out.push_back({"IUnknown", "ULONG", "AddRef", {}});
    Out.push_back({"IUnknown", "ULONG", "Release", {}});
    return;
  }
  if (BaseName == "IDispatch") {
    collectInheritedVtbl(Unit, "IUnknown", Out, Visited);
    Out.push_back({"IDispatch", "HRESULT", "GetTypeInfoCount",
                   {{"UINT *", "pctinfo"}}});
    Out.push_back({"IDispatch", "HRESULT", "GetTypeInfo",
                   {{"UINT", "iTInfo"},
                    {"LCID", "lcid"},
                    {"ITypeInfo **", "ppTInfo"}}});
    Out.push_back({"IDispatch", "HRESULT", "GetIDsOfNames",
                   {{"REFIID", "riid"},
                    {"LPOLESTR *", "rgszNames"},
                    {"UINT", "cNames"},
                    {"LCID", "lcid"},
                    {"DISPID *", "rgDispId"}}});
    Out.push_back({"IDispatch", "HRESULT", "Invoke",
                   {{"DISPID", "dispIdMember"},
                    {"REFIID", "riid"},
                    {"LCID", "lcid"},
                    {"WORD", "wFlags"},
                    {"DISPPARAMS *", "pDispParams"},
                    {"VARIANT *", "pVarResult"},
                    {"EXCEPINFO *", "pExcepInfo"},
                    {"UINT *", "puArgErr"}}});
    return;
  }
  if (BaseName == "IInspectable") {
    collectInheritedVtbl(Unit, "IUnknown", Out, Visited);
    Out.push_back({"IInspectable", "HRESULT", "GetIids",
                   {{"ULONG *", "iidCount"}, {"IID **", "iids"}}});
    Out.push_back({"IInspectable", "HRESULT", "GetRuntimeClassName",
                   {{"HSTRING *", "className"}}});
    Out.push_back({"IInspectable", "HRESULT", "GetTrustLevel",
                   {{"TrustLevel *", "trustLevel"}}});
    return;
  }

  if (const InterfaceDecl *Parent = Unit.findInterface(BaseName)) {
    collectInheritedVtbl(Unit, Parent->BaseName, Out, Visited);
    for (const auto &M : Parent->Methods) {
      VtblEntry E;
      E.OwnerInterface = Parent->Name;
      E.ReturnType = M.ReturnType.toCType();
      E.MethodName = M.getEffectiveName();
      for (const auto &P : M.Params)
        E.Params.push_back({P.Type.toCType(), P.Name});
      Out.push_back(std::move(E));
    }
  } else {
    // Unknown external base interface: assume IUnknown-derived.
    collectInheritedVtbl(Unit, "IUnknown", Out, Visited);
  }
}

static void emitCVtblAndMacros(raw_ostream &OS, const MIDLUnit &Unit,
                               const InterfaceDecl &Itf, StringRef CTypeName,
                               bool WinRT, bool NsPrefix) {
  std::vector<VtblEntry> Entries;
  std::set<std::string> Visited;
  std::string Base = Itf.BaseName;
  if (Base.empty() && Itf.IsDispInterface)
    Base = "IDispatch";
  else if (Base.empty() && WinRT)
    Base = "IInspectable";
  else if (Base.empty())
    Base = "IUnknown";
  collectInheritedVtbl(Unit, Base, Entries, Visited);

  if (!Itf.IsDispInterface) {
    for (const auto &M : Itf.Methods) {
      VtblEntry E;
      E.OwnerInterface = CTypeName.str();
      E.ReturnType = M.ReturnType.toCType(WinRT, NsPrefix, /*IsCpp=*/false,
                                          Itf.Namespace);
      E.MethodName = M.getEffectiveName();
      for (const auto &P : M.Params)
        E.Params.push_back(
            {P.Type.toCType(WinRT, NsPrefix, /*IsCpp=*/false, Itf.Namespace),
             P.Name});
      Entries.push_back(std::move(E));
    }
  }

  OS << "    typedef struct " << CTypeName << "Vtbl\n";
  OS << "    {\n";
  OS << "        BEGIN_INTERFACE\n\n";
  for (const auto &E : Entries) {
    OS << "        DECLSPEC_XFGVIRT(" << E.OwnerInterface << ", "
       << E.MethodName << ")\n";
    OS << "        " << E.ReturnType << " ( STDMETHODCALLTYPE *" << E.MethodName
       << " )(\n";
    OS << "            " << CTypeName << " * This";
    for (const auto &P : E.Params)
      OS << ",\n            " << P.first << " " << P.second;
    OS << ");\n\n";
  }
  OS << "        END_INTERFACE\n";
  OS << "    } " << CTypeName << "Vtbl;\n\n";

  OS << "    interface " << CTypeName << "\n";
  OS << "    {\n";
  OS << "        CONST_VTBL struct " << CTypeName << "Vtbl *lpVtbl;\n";
  OS << "    };\n\n";

  OS << "#ifdef COBJMACROS\n";
  for (const auto &E : Entries) {
    OS << "#define " << CTypeName << "_" << E.MethodName << "(This";
    for (const auto &P : E.Params)
      OS << "," << P.second;
    OS << ") \\\n";
    OS << "    ( (This)->lpVtbl -> " << E.MethodName << "(This";
    for (const auto &P : E.Params)
      OS << "," << P.second;
    OS << ") )\n\n";
  }
  OS << "#endif /* COBJMACROS */\n";
}

static void emitClassicEnum(raw_ostream &OS, const EnumDecl &ED) {
  std::string Tag = ED.Name.empty() ? ED.TypedefName : ED.Name;
  std::string Alias = ED.effectiveName();
  if (!ED.TypedefName.empty())
    OS << "typedef ";
  OS << "enum " << Tag << "\n{\n";
  for (size_t I = 0; I < ED.Values.size(); ++I) {
    const auto &V = ED.Values[I];
    OS << "    " << V.Name << " = " << V.Value;
    if (I + 1 < ED.Values.size())
      OS << ",";
    OS << "\n";
  }
  OS << "}";
  if (!ED.TypedefName.empty())
    OS << " " << Alias;
  OS << ";\n\n";
}

static void emitClassicStruct(raw_ostream &OS, const StructDecl &SD) {
  StringRef Kw = SD.IsUnion ? "union" : "struct";
  std::string Tag = SD.Name.empty() ? SD.TypedefName : SD.Name;
  std::string Alias = SD.effectiveName();
  if (!SD.TypedefName.empty())
    OS << "typedef ";
  OS << Kw << " " << Tag << "\n{\n";
  for (const auto &F : SD.Fields) {
    OS << "    " << F.Type.toCType() << " " << F.Name;
    if (F.Type.IsArray)
      OS << "[" << F.Type.ArraySizeExpr << "]";
    OS << ";\n";
  }
  OS << "}";
  if (!SD.TypedefName.empty())
    OS << " " << Alias;
  OS << ";\n\n";
}

static void emitClassicTypedef(raw_ostream &OS, const TypedefDecl &TD) {
  OS << "typedef " << TD.Underlying.toCType() << " " << TD.Name;
  if (TD.Underlying.IsArray)
    OS << "[" << TD.Underlying.ArraySizeExpr << "]";
  OS << ";\n\n";
}

static void emitClassicConst(raw_ostream &OS, const ConstDecl &CD) {
  OS << "#define " << CD.Name << " ( " << CD.ValueExpr << " )\n\n";
}

static void emitClassicInterface(raw_ostream &OS, const MIDLUnit &Unit,
                                 const InterfaceDecl &Itf,
                                 const MidlOptions &Opts) {
  if (Itf.IsForwardDecl)
    return;

  OS << "#ifndef __" << Itf.Name << "_INTERFACE_DEFINED__\n";
  OS << "#define __" << Itf.Name << "_INTERFACE_DEFINED__\n\n";

  if (!Itf.isObjectInterface()) {
    // Classic DCE/RPC non-object interface.
    auto [Maj, Min] = Itf.Attrs.getVersion();
    for (const auto &M : Itf.Methods) {
      OS << M.ReturnType.toCType() << " " << M.Name << "(\n";
      if (M.Params.empty()) {
        OS << "    void";
      } else {
        for (size_t I = 0; I < M.Params.size(); ++I) {
          const auto &P = M.Params[I];
          OS << "    " << formatParamAttrComment(P.Attrs) << P.Type.toCType()
             << " " << P.Name;
          if (I + 1 < M.Params.size())
            OS << ",\n";
        }
      }
      OS << ");\n\n";
    }
    OS << "extern RPC_IF_HANDLE " << Itf.Name << "_v" << Maj << "_" << Min
       << "_c_ifspec;\n";
    OS << "extern RPC_IF_HANDLE " << Itf.Name << "_v" << Maj << "_" << Min
       << "_s_ifspec;\n";
    OS << "#endif /* __" << Itf.Name << "_INTERFACE_DEFINED__ */\n\n";
    return;
  }

  std::string GuidSym =
      (Itf.IsDispInterface ? "DIID_" : "IID_") + Itf.Name;
  emitGuidDecl(OS, "IID", GuidSym, Itf.Attrs.getUuid(), Opts.DefineGuids);
  OS << "\n";

  std::string UuidStr =
      Itf.Attrs.getUuid() ? Itf.Attrs.getUuid()->toString()
                          : "00000000-0000-0000-0000-000000000000";
  std::string Base = Itf.BaseName;
  if (Base.empty())
    Base = Itf.IsDispInterface ? "IDispatch" : "IUnknown";

  OS << "#if defined(__cplusplus) && !defined(CINTERFACE)\n\n";
  OS << "    MIDL_INTERFACE(\"" << UuidStr << "\")\n";
  OS << "    " << Itf.Name << " : public " << Base << "\n";
  OS << "    {\n";
  if (!Itf.IsDispInterface) {
    OS << "    public:\n";
    for (const auto &M : Itf.Methods) {
      OS << "        virtual " << M.ReturnType.toCType()
         << " STDMETHODCALLTYPE " << M.getEffectiveName() << "(";
      if (M.Params.empty()) {
        OS << " void";
      } else {
        OS << "\n";
        for (size_t I = 0; I < M.Params.size(); ++I) {
          const auto &P = M.Params[I];
          OS << "            " << formatParamAttrComment(P.Attrs)
             << P.Type.toCType() << " " << P.Name;
          if (I + 1 < M.Params.size())
            OS << ",\n";
        }
      }
      OS << ") = 0;\n\n";
    }
  }
  OS << "    };\n\n";
  OS << "#else /* C style interface */\n\n";
  emitCVtblAndMacros(OS, Unit, Itf, Itf.Name, /*WinRT=*/false,
                     /*NsPrefix=*/false);
  OS << "\n#endif /* C style interface */\n\n";
  OS << "#endif /* __" << Itf.Name << "_INTERFACE_DEFINED__ */\n\n";
}

static void emitClassicCoClass(raw_ostream &OS, const CoClassDecl &CC,
                               const MidlOptions &Opts) {
  emitGuidDecl(OS, "CLSID", "CLSID_" + CC.Name, CC.Attrs.getUuid(),
               Opts.DefineGuids);
  OS << "\n#ifdef __cplusplus\n";
  if (auto G = CC.Attrs.getUuid()) {
    OS << "class DECLSPEC_UUID(\"" << G->toString() << "\")\n";
  } else {
    OS << "class\n";
  }
  OS << CC.Name << ";\n";
  OS << "#endif\n\n";
}

static std::string emitClassicHeader(const MIDLUnit &Unit,
                                     const MidlOptions &Opts,
                                     StringRef HeaderBasename) {
  std::string Buf;
  raw_string_ostream OS(Buf);

  std::string Guard = "__" + sanitizeGuard(HeaderBasename) + "__";

  OS << "/* File created by llvm-midl */\n\n";
  OS << "#pragma warning( disable: 4049 )\n\n";
  OS << "#ifndef __REQUIRED_RPCNDR_H_VERSION__\n";
  OS << "#define __REQUIRED_RPCNDR_H_VERSION__ 475\n";
  OS << "#endif\n\n";
  OS << "#include \"rpc.h\"\n";
  OS << "#include \"rpcndr.h\"\n\n";
  OS << "#ifndef __RPCNDR_H_VERSION__\n";
  OS << "#error this stub requires an updated version of <rpcndr.h>\n";
  OS << "#endif\n\n";

  if (Unit.hasObjectInterfaces() || !Unit.Libraries.empty()) {
    OS << "#ifndef COM_NO_WINDOWS_H\n";
    OS << "#include \"windows.h\"\n";
    OS << "#include \"ole2.h\"\n";
    OS << "#endif /*COM_NO_WINDOWS_H*/\n\n";
  }

  OS << "#ifndef " << Guard << "\n";
  OS << "#define " << Guard << "\n\n";
  OS << "#if defined(_MSC_VER) && (_MSC_VER >= 1020)\n";
  OS << "#pragma once\n";
  OS << "#endif\n\n";
  OS << "#ifndef DECLSPEC_XFGVIRT\n";
  OS << "#if defined(_CONTROL_FLOW_GUARD_XFG)\n";
  OS << "#define DECLSPEC_XFGVIRT(base, func) __declspec(xfg_virtual(base, func))\n";
  OS << "#else\n";
  OS << "#define DECLSPEC_XFGVIRT(base, func)\n";
  OS << "#endif\n";
  OS << "#endif\n\n";

  // Forward declarations for interfaces & coclasses.
  OS << "/* Forward Declarations */\n\n";
  StringSet<> EmittedFwd;
  auto emitItfFwd = [&](const InterfaceDecl &Itf) {
    if (!Itf.isObjectInterface() || !EmittedFwd.insert(Itf.Name).second)
      return;
    OS << "#ifndef __" << Itf.Name << "_FWD_DEFINED__\n";
    OS << "#define __" << Itf.Name << "_FWD_DEFINED__\n";
    OS << "typedef interface " << Itf.Name << " " << Itf.Name << ";\n";
    OS << "#endif /* __" << Itf.Name << "_FWD_DEFINED__ */\n\n";
  };
  auto emitCCFwd = [&](const CoClassDecl &CC) {
    if (!EmittedFwd.insert(CC.Name).second)
      return;
    OS << "#ifndef __" << CC.Name << "_FWD_DEFINED__\n";
    OS << "#define __" << CC.Name << "_FWD_DEFINED__\n";
    OS << "#ifdef __cplusplus\n";
    OS << "typedef class " << CC.Name << " " << CC.Name << ";\n";
    OS << "#else\n";
    OS << "typedef struct " << CC.Name << " " << CC.Name << ";\n";
    OS << "#endif /* __cplusplus */\n";
    OS << "#endif /* __" << CC.Name << "_FWD_DEFINED__ */\n\n";
  };

  for (const auto &Itf : Unit.Interfaces)
    emitItfFwd(Itf);
  for (const auto &CC : Unit.CoClasses)
    emitCCFwd(CC);
  for (const auto &Lib : Unit.Libraries) {
    for (const auto &Itf : Lib.Interfaces)
      emitItfFwd(Itf);
    for (const auto &CC : Lib.CoClasses)
      emitCCFwd(CC);
  }

  // Imported IDL headers.
  if (!Unit.Imports.empty()) {
    OS << "/* header files for imported files */\n";
    for (const auto &Imp : Unit.Imports) {
      SmallString<128> HPath(Imp);
      sys::path::replace_extension(HPath, ".h");
      OS << "#include \"" << HPath << "\"\n";
    }
    OS << "\n";
  }

  OS << "#ifdef __cplusplus\nextern \"C\"{\n#endif\n\n";

  for (const auto &Item : Unit.Order) {
    switch (Item.Kind) {
    case TopLevelKind::CppQuote:
      OS << Unit.CppQuotes[Item.Index].Text << "\n";
      break;
    case TopLevelKind::Enum:
      emitClassicEnum(OS, Unit.Enums[Item.Index]);
      break;
    case TopLevelKind::Struct:
      emitClassicStruct(OS, Unit.Structs[Item.Index]);
      break;
    case TopLevelKind::Typedef:
      emitClassicTypedef(OS, Unit.Typedefs[Item.Index]);
      break;
    case TopLevelKind::Const:
      emitClassicConst(OS, Unit.Constants[Item.Index]);
      break;
    case TopLevelKind::Interface:
      emitClassicInterface(OS, Unit, Unit.Interfaces[Item.Index], Opts);
      break;
    case TopLevelKind::CoClass:
      emitClassicCoClass(OS, Unit.CoClasses[Item.Index], Opts);
      break;
    case TopLevelKind::Library: {
      const auto &Lib = Unit.Libraries[Item.Index];
      OS << "#ifndef __" << Lib.Name << "_LIBRARY_DEFINED__\n";
      OS << "#define __" << Lib.Name << "_LIBRARY_DEFINED__\n\n";
      emitGuidDecl(OS, "IID", "LIBID_" + Lib.Name, Lib.Attrs.getUuid(),
                   Opts.DefineGuids);
      OS << "\n";
      for (const auto &E : Lib.Enums)
        emitClassicEnum(OS, E);
      for (const auto &S : Lib.Structs)
        emitClassicStruct(OS, S);
      for (const auto &TD : Lib.Typedefs)
        emitClassicTypedef(OS, TD);
      for (const auto &C : Lib.Constants)
        emitClassicConst(OS, C);
      for (const auto &I : Lib.Interfaces)
        emitClassicInterface(OS, Unit, I, Opts);
      for (const auto &CC : Lib.CoClasses)
        emitClassicCoClass(OS, CC, Opts);
      OS << "#endif /* __" << Lib.Name << "_LIBRARY_DEFINED__ */\n\n";
      break;
    }
    default:
      break;
    }
  }

  // Emit user-marshal prototypes if BSTR / VARIANT / HWND are used.
  StringSet<> UserMarshalTypes;
  auto scanParams = [&](const InterfaceDecl &Itf) {
    for (const auto &M : Itf.Methods) {
      for (const auto &P : M.Params) {
        if (P.Type.BaseName == "BSTR" || P.Type.BaseName == "VARIANT" ||
            P.Type.BaseName == "HWND")
          UserMarshalTypes.insert(P.Type.BaseName);
      }
    }
  };
  for (const auto &I : Unit.Interfaces)
    scanParams(I);
  for (const auto &L : Unit.Libraries)
    for (const auto &I : L.Interfaces)
      scanParams(I);

  OS << "/* Additional Prototypes for ALL interfaces */\n\n";
  for (const auto &Entry : UserMarshalTypes) {
    StringRef T = Entry.getKey();
    OS << "unsigned long             __RPC_USER  " << T
       << "_UserSize(     unsigned long *, unsigned long            , " << T
       << " * );\n";
    OS << "unsigned char * __RPC_USER  " << T
       << "_UserMarshal(  unsigned long *, unsigned char *, " << T << " * );\n";
    OS << "unsigned char * __RPC_USER  " << T
       << "_UserUnmarshal(unsigned long *, unsigned char *, " << T << " * );\n";
    OS << "void                      __RPC_USER  " << T
       << "_UserFree(     unsigned long *, " << T << " * );\n\n";
  }
  OS << "/* end of Additional Prototypes */\n\n";

  OS << "#ifdef __cplusplus\n}\n#endif\n\n";
  OS << "#endif /* " << Guard << " */\n";
  return Buf;
}

static std::string emitWinRTHeader(const MIDLUnit &Unit,
                                   const MidlOptions &Opts,
                                   StringRef HeaderBasename) {
  std::string Buf;
  raw_string_ostream OS(Buf);

  std::string Guard = "__" + sanitizeGuard(HeaderBasename) + "__";

  OS << "/* WinRT Header file automatically generated by llvm-midl */\n\n";
  OS << "#pragma warning( disable: 4049 )\n\n";
  OS << "#ifndef __REQUIRED_RPCNDR_H_VERSION__\n";
  OS << "#define __REQUIRED_RPCNDR_H_VERSION__ 500\n";
  OS << "#endif\n\n";
  OS << "#include <rpc.h>\n";
  OS << "#include <rpcndr.h>\n\n";
  OS << "#ifndef COM_NO_WINDOWS_H\n";
  OS << "#include <windows.h>\n";
  OS << "#include <ole2.h>\n";
  OS << "#endif /*COM_NO_WINDOWS_H*/\n\n";
  OS << "#ifndef " << Guard << "\n";
  OS << "#define " << Guard << "\n";
  OS << "#pragma once\n\n";

  OS << "#if !defined(DISABLE_NS_PREFIX_CHECKS)\n";
  OS << "#define CHECK_NS_PREFIX_STATE \""
     << (Opts.NsPrefix ? "always" : "never") << "\"\n";
  OS << "#endif\n\n";

  OS << "#pragma push_macro(\"MIDL_CONST_ID\")\n";
  OS << "#undef MIDL_CONST_ID\n";
  OS << "#define MIDL_CONST_ID const __declspec(selectany)\n\n";

  OS << "#ifndef DECLSPEC_XFGVIRT\n";
  OS << "#define DECLSPEC_XFGVIRT(base, func)\n";
  OS << "#endif\n\n";

  OS << "#include \"winrtbase.h\"\n";
  for (const auto &Imp : Unit.Imports) {
    SmallString<128> HPath(Imp);
    sys::path::replace_extension(HPath, ".h");
    OS << "#include \"" << HPath << "\"\n";
  }
  OS << "\n";

  // ===================== C++ ABI Section =====================
  OS << "#if defined(__cplusplus) && !defined(CINTERFACE)\n\n";

  // Forward declarations
  OS << "/* Forward Declarations */\n";
  StringSet<> FwdDone;
  for (const auto &Itf : Unit.Interfaces) {
    std::string Mangled = mangleWinRTName(Itf.Namespace, Itf.Name, Opts.NsPrefix);
    if (!FwdDone.insert(Mangled).second)
      continue;
    OS << "#ifndef __" << Mangled << "_FWD_DEFINED__\n";
    OS << "#define __" << Mangled << "_FWD_DEFINED__\n";
    openNamespaces(OS, Itf.Namespace, Opts.NsPrefix);
    OS << "    interface " << Itf.Name << ";\n";
    closeNamespaces(OS, Itf.Namespace, Opts.NsPrefix);
    OS << "#define " << Mangled << " "
       << cppQualifiedName(Itf.Namespace, Itf.Name, Opts.NsPrefix) << "\n";
    OS << "#endif /* __" << Mangled << "_FWD_DEFINED__ */\n\n";
  }

  for (const auto &C : Unit.CppQuotes)
    OS << C.Text << "\n";

  // Enums
  for (const auto &ED : Unit.Enums) {
    std::string Name = ED.effectiveName();
    openNamespaces(OS, ED.Namespace, Opts.NsPrefix);
    if (Opts.EnumClass)
      OS << "enum class " << Name << " : int\n{\n";
    else
      OS << "enum " << Name << " : int\n{\n";
    for (const auto &V : ED.Values) {
      std::string EnumeratorName = V.Name;
      if (!Opts.EnumClass && !StringRef(EnumeratorName).starts_with(Name + "_"))
        EnumeratorName = Name + "_" + V.Name;
      OS << "    " << EnumeratorName << " = " << V.Value << ",\n";
    }
    OS << "};\n";
    closeNamespaces(OS, ED.Namespace, Opts.NsPrefix);
    OS << "\n";
  }

  // Structs
  for (const auto &SD : Unit.Structs) {
    std::string Name = SD.effectiveName();
    openNamespaces(OS, SD.Namespace, Opts.NsPrefix);
    OS << "struct " << Name << "\n{\n";
    for (const auto &F : SD.Fields) {
      OS << "    "
         << F.Type.toCType(/*WinRT=*/true, Opts.NsPrefix, /*IsCpp=*/true,
                           SD.Namespace)
         << " " << F.Name << ";\n";
    }
    OS << "};\n";
    closeNamespaces(OS, SD.Namespace, Opts.NsPrefix);
    OS << "\n";
  }

  // Runtimeclass forward class decls
  for (const auto &RC : Unit.RuntimeClasses) {
    if (RC.IsForwardDecl)
      continue;
    openNamespaces(OS, RC.Namespace, Opts.NsPrefix);
    OS << "class " << RC.Name << ";\n";
    closeNamespaces(OS, RC.Namespace, Opts.NsPrefix);
    OS << "\n";
  }

  // Interfaces
  for (const auto &Itf : Unit.Interfaces) {
    if (Itf.IsForwardDecl)
      continue;
    std::string Mangled = mangleWinRTName(Itf.Namespace, Itf.Name, Opts.NsPrefix);
    std::string Flat = flatWinRTName(Itf.Namespace, Itf.Name);
    std::string FullName =
        Itf.Namespace.empty() ? Itf.Name : (Itf.Namespace + "." + Itf.Name);
    std::string UuidStr =
        Itf.Attrs.getUuid() ? Itf.Attrs.getUuid()->toString()
                            : "00000000-0000-0000-0000-000000000000";

    if (!Itf.SeedComment.empty()) {
      OS << "/* Interface IID generation seed: " << Itf.SeedComment << " */\n";
    }
    OS << "#if !defined(__" << Mangled << "_INTERFACE_DEFINED__)\n";
    OS << "#define __" << Mangled << "_INTERFACE_DEFINED__\n";
    OS << "extern const __declspec(selectany) WCHAR InterfaceName_" << Flat
       << "[] = L\"" << FullName << "\";\n";
    openNamespaces(OS, Itf.Namespace, Opts.NsPrefix);
    OS << "MIDL_INTERFACE(\"" << UuidStr << "\")\n";
    OS << Itf.Name << " : public "
       << (Itf.BaseName.empty() ? "IInspectable" : Itf.BaseName) << "\n";
    OS << "{\npublic:\n";
    for (const auto &M : Itf.Methods) {
      OS << "    virtual "
         << M.ReturnType.toCType(/*WinRT=*/true, Opts.NsPrefix, /*IsCpp=*/true,
                                 Itf.Namespace)
         << " STDMETHODCALLTYPE " << M.getEffectiveName() << "(";
      for (size_t I = 0; I < M.Params.size(); ++I) {
        if (I > 0)
          OS << ", ";
        const auto &P = M.Params[I];
        OS << formatParamAttrComment(P.Attrs)
           << P.Type.toCType(/*WinRT=*/true, Opts.NsPrefix, /*IsCpp=*/true,
                             Itf.Namespace)
           << " " << P.Name;
      }
      OS << ") = 0;\n";
    }
    OS << "};\n";
    OS << "MIDL_CONST_ID IID & IID_" << Itf.Name << " = __uuidof(" << Itf.Name
       << ");\n";
    closeNamespaces(OS, Itf.Namespace, Opts.NsPrefix);
    emitGuidDecl(OS, "IID", "IID_" + Mangled, Itf.Attrs.getUuid(),
                 Opts.DefineGuids);
    OS << "#endif /* __" << Mangled << "_INTERFACE_DEFINED__ */\n\n";
  }

  // RuntimeClass name strings
  for (const auto &RC : Unit.RuntimeClasses) {
    if (RC.IsForwardDecl)
      continue;
    std::string Flat = flatWinRTName(RC.Namespace, RC.Name);
    std::string FullName =
        RC.Namespace.empty() ? RC.Name : (RC.Namespace + "." + RC.Name);
    OS << "#ifndef RUNTIMECLASS_" << Flat << "_DEFINED\n";
    OS << "#define RUNTIMECLASS_" << Flat << "_DEFINED\n";
    OS << "extern const __declspec(selectany) WCHAR RuntimeClass_" << Flat
       << "[] = L\"" << FullName << "\";\n";
    OS << "#endif\n\n";
  }

  // ===================== C ABI Section =====================
  OS << "#else /* !defined(__cplusplus) || defined(CINTERFACE) */\n\n";
  for (const auto &ED : Unit.Enums) {
    std::string Name = ED.effectiveName();
    std::string Mangled = mangleWinRTName(ED.Namespace, Name, Opts.NsPrefix);
    OS << "enum " << Mangled << "\n{\n";
    for (const auto &V : ED.Values) {
      std::string EName = StringRef(V.Name).starts_with(Name + "_")
                              ? V.Name
                              : (Name + "_" + V.Name);
      OS << "    " << EName << " = " << V.Value << ",\n";
    }
    OS << "};\n\n";
  }
  for (const auto &SD : Unit.Structs) {
    std::string Name = SD.effectiveName();
    std::string Mangled = mangleWinRTName(SD.Namespace, Name, Opts.NsPrefix);
    OS << "struct " << Mangled << "\n{\n";
    for (const auto &F : SD.Fields) {
      OS << "    "
         << F.Type.toCType(/*WinRT=*/true, Opts.NsPrefix, /*IsCpp=*/false,
                           SD.Namespace)
         << " " << F.Name << ";\n";
    }
    OS << "};\n\n";
  }
  for (const auto &Itf : Unit.Interfaces) {
    if (Itf.IsForwardDecl)
      continue;
    std::string Mangled = mangleWinRTName(Itf.Namespace, Itf.Name, Opts.NsPrefix);
    std::string Flat = flatWinRTName(Itf.Namespace, Itf.Name);
    std::string FullName =
        Itf.Namespace.empty() ? Itf.Name : (Itf.Namespace + "." + Itf.Name);
    OS << "#if !defined(__" << Mangled << "_INTERFACE_DEFINED__)\n";
    OS << "#define __" << Mangled << "_INTERFACE_DEFINED__\n";
    OS << "typedef interface " << Mangled << " " << Mangled << ";\n";
    OS << "extern const __declspec(selectany) WCHAR InterfaceName_" << Flat
       << "[] = L\"" << FullName << "\";\n";
    emitCVtblAndMacros(OS, Unit, Itf, Mangled, /*WinRT=*/true, Opts.NsPrefix);
    emitGuidDecl(OS, "IID", "IID_" + Mangled, Itf.Attrs.getUuid(),
                 Opts.DefineGuids);
    OS << "#endif\n\n";
  }
  OS << "#endif /* defined(__cplusplus) && !defined(CINTERFACE) */\n\n";
  OS << "#pragma pop_macro(\"MIDL_CONST_ID\")\n";
  OS << "#endif /* " << Guard << " */\n";
  return Buf;
}

} // namespace

std::string llvm::midl::emitHeader(const MIDLUnit &Unit,
                                   const MidlOptions &Opts,
                                   StringRef HeaderBasename) {
  if (Opts.WinRT)
    return emitWinRTHeader(Unit, Opts, HeaderBasename);
  return emitClassicHeader(Unit, Opts, HeaderBasename);
}

std::string llvm::midl::emitIIDFile(const MIDLUnit &Unit,
                                    const MidlOptions &Opts) {
  std::string Buf;
  raw_string_ostream OS(Buf);

  OS << "/* this ALWAYS GENERATED file contains the IIDs and CLSIDs */\n";
  OS << "/* File created by llvm-midl */\n\n";
  OS << "#pragma warning( disable: 4049 )\n\n";
  OS << "#ifdef __cplusplus\nextern \"C\"{\n#endif\n\n";
  OS << "#include <rpc.h>\n";
  OS << "#include <rpcndr.h>\n\n";
  OS << "#ifdef _MIDL_USE_GUIDDEF_\n\n";
  OS << "#ifndef INITGUID\n";
  OS << "#define INITGUID\n";
  OS << "#include <guiddef.h>\n";
  OS << "#undef INITGUID\n";
  OS << "#else\n";
  OS << "#include <guiddef.h>\n";
  OS << "#endif\n\n";
  OS << "#define MIDL_DEFINE_GUID(type,name,l,w1,w2,b1,b2,b3,b4,b5,b6,b7,b8) \\\n";
  OS << "        DEFINE_GUID(name,l,w1,w2,b1,b2,b3,b4,b5,b6,b7,b8)\n\n";
  OS << "#else /* !_MIDL_USE_GUIDDEF_ */\n\n";
  OS << "#ifndef __IID_DEFINED__\n";
  OS << "#define __IID_DEFINED__\n";
  OS << "typedef struct _IID\n{\n";
  OS << "    unsigned long x;\n";
  OS << "    unsigned short s1;\n";
  OS << "    unsigned short s2;\n";
  OS << "    unsigned char  c[8];\n";
  OS << "} IID;\n";
  OS << "#endif /* __IID_DEFINED__ */\n\n";
  OS << "#ifndef CLSID_DEFINED\n";
  OS << "#define CLSID_DEFINED\n";
  OS << "typedef IID CLSID;\n";
  OS << "#endif /* CLSID_DEFINED */\n\n";
  OS << "#define MIDL_DEFINE_GUID(type,name,l,w1,w2,b1,b2,b3,b4,b5,b6,b7,b8) \\\n";
  OS << "        EXTERN_C __declspec(selectany) const type name = {l,w1,w2,{b1,b2,b3,b4,b5,b6,b7,b8}}\n\n";
  OS << "#endif /* !_MIDL_USE_GUIDDEF_ */\n\n";

  auto emitItfGuid = [&](const InterfaceDecl &Itf) {
    if (Itf.IsForwardDecl || !Itf.isObjectInterface())
      return;
    auto G = Itf.Attrs.getUuid();
    if (!G)
      return;
    std::string Sym;
    if (Opts.WinRT)
      Sym = "IID_" + mangleWinRTName(Itf.Namespace, Itf.Name, Opts.NsPrefix);
    else
      Sym = (Itf.IsDispInterface ? "DIID_" : "IID_") + Itf.Name;
    OS << "MIDL_DEFINE_GUID(IID, " << Sym << "," << G->toMacroArgs() << ");\n\n";
  };

  for (const auto &Itf : Unit.Interfaces)
    emitItfGuid(Itf);
  for (const auto &CC : Unit.CoClasses) {
    if (auto G = CC.Attrs.getUuid())
      OS << "MIDL_DEFINE_GUID(CLSID, CLSID_" << CC.Name << ","
         << G->toMacroArgs() << ");\n\n";
  }
  for (const auto &Lib : Unit.Libraries) {
    if (auto G = Lib.Attrs.getUuid())
      OS << "MIDL_DEFINE_GUID(IID, LIBID_" << Lib.Name << ","
         << G->toMacroArgs() << ");\n\n";
    for (const auto &Itf : Lib.Interfaces)
      emitItfGuid(Itf);
    for (const auto &CC : Lib.CoClasses) {
      if (auto G = CC.Attrs.getUuid())
        OS << "MIDL_DEFINE_GUID(CLSID, CLSID_" << CC.Name << ","
           << G->toMacroArgs() << ");\n\n";
    }
  }

  OS << "#undef MIDL_DEFINE_GUID\n\n";
  OS << "#ifdef __cplusplus\n}\n#endif\n";
  return Buf;
}
