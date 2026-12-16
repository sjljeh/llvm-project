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
       << " = " << G->formatCInit(/*Upper=*/false, /*Spaces=*/false) << ";\n";
  } else {
    OS << "EXTERN_C const " << Type << " " << SymName << ";\n";
  }
}

static void emitArrayDims(raw_ostream &OS, const TypeRef &T) {
  if (!T.ArrayDims.empty()) {
    for (const auto &D : T.ArrayDims)
      OS << "[" << D << "]";
  } else if (T.IsArray) {
    OS << "[" << T.ArraySizeExpr << "]";
  }
}

//===----------------------------------------------------------------------===//
// WinRT ABI Type Helpers
//===----------------------------------------------------------------------===//

static const DelegateDecl *findWinRTDelegate(const MIDLUnit &Unit,
                                             StringRef Name, StringRef CurNS) {
  std::string Qual = (Name.contains('.') || CurNS.empty())
                         ? Name.str()
                         : (CurNS + "." + Name).str();
  for (const auto &D : Unit.Delegates) {
    std::string Full =
        D.Namespace.empty() ? D.Name : (D.Namespace + "." + D.Name);
    if (D.Name == Name || Full == Qual)
      return &D;
  }
  return nullptr;
}

static const RuntimeClassDecl *
findWinRTRuntimeClass(const MIDLUnit &Unit, StringRef Name, StringRef CurNS) {
  std::string Qual = (Name.contains('.') || CurNS.empty())
                         ? Name.str()
                         : (CurNS + "." + Name).str();
  for (const auto &RC : Unit.RuntimeClasses) {
    std::string Full =
        RC.Namespace.empty() ? RC.Name : (RC.Namespace + "." + RC.Name);
    if (RC.Name == Name || Full == Qual)
      return &RC;
  }
  return nullptr;
}

static const InterfaceDecl *findWinRTInterface(const MIDLUnit &Unit,
                                               StringRef Name,
                                               StringRef CurNS) {
  std::string Qual = (Name.contains('.') || CurNS.empty())
                         ? Name.str()
                         : (CurNS + "." + Name).str();
  for (const auto &I : Unit.Interfaces) {
    std::string Full =
        I.Namespace.empty() ? I.Name : (I.Namespace + "." + I.Name);
    if (I.Name == Name || Full == Qual)
      return &I;
  }
  return nullptr;
}

/// Format a WinRT ABI type for C++ or C headers, automatically mapping
/// delegates (`FooHandler` -> `IFooHandler *`), runtimeclasses (`Widget` ->
/// `IWidget *`), interfaces (`IBar` -> `IBar *`), and generics (`IVector<T>` ->
/// `IVector<T> *`).
static std::string formatWinRTAbiType(const MIDLUnit &Unit, const TypeRef &T,
                                      bool NsPrefix, bool IsCpp,
                                      StringRef CurNS,
                                      int ExtraPtrs = 0) {
  TypeRef Adj = T;
  Adj.IsArray = false; // Array expansion handled by caller.

  bool AddRefPtr = false;
  if (!Adj.GenericArgs.empty()) {
    // Recursively adjust generic arguments that are themselves WinRT ref types.
    AddRefPtr = true;
  } else if (const DelegateDecl *Del =
                 findWinRTDelegate(Unit, Adj.BaseName, CurNS)) {
    std::string IName = "I" + Del->Name;
    if (!Del->Namespace.empty() && Del->Namespace != CurNS)
      Adj.BaseName = Del->Namespace + "." + IName;
    else
      Adj.BaseName = IName;
    AddRefPtr = true;
  } else if (const RuntimeClassDecl *RC =
                 findWinRTRuntimeClass(Unit, Adj.BaseName, CurNS)) {
    std::string DefItf = "I" + RC->Name;
    for (const auto &Impl : RC->ImplementedInterfaces) {
      if (Impl.Attrs.has("default")) {
        DefItf = Impl.InterfaceName;
        break;
      }
    }
    if (!RC->Namespace.empty() && RC->Namespace != CurNS &&
        DefItf.find('.') == std::string::npos)
      Adj.BaseName = RC->Namespace + "." + DefItf;
    else
      Adj.BaseName = DefItf;
    AddRefPtr = true;
  } else if (findWinRTInterface(Unit, Adj.BaseName, CurNS) != nullptr) {
    AddRefPtr = true;
  } else if (Adj.BaseName == "IInspectable" || Adj.BaseName == "IUnknown") {
    AddRefPtr = true;
  } else if (const ReferencedWinMDType *Ref =
                 Unit.findReferencedWinMDType(Adj.BaseName, CurNS)) {
    if (!Ref->isValueType())
      AddRefPtr = true;
  }

  if (AddRefPtr)
    Adj.PointerDepth += 1;
  Adj.PointerDepth += ExtraPtrs;

  // Format generic arguments using WinRT ABI rules as well.
  if (!Adj.GenericArgs.empty() && IsCpp) {
    std::string Out;
    if (Adj.IsConst)
      Out += "const ";
    if (Adj.BaseName.find('.') != std::string::npos) {
      if (NsPrefix)
        Out += "ABI::";
      for (char C : Adj.BaseName) {
        if (C == '.')
          Out += "::";
        else
          Out.push_back(C);
      }
    } else {
      Out += Adj.BaseName;
    }
    Out += "<";
    for (size_t I = 0; I < Adj.GenericArgs.size(); ++I) {
      if (I > 0)
        Out += ", ";
      Out += formatWinRTAbiType(Unit, Adj.GenericArgs[I], NsPrefix,
                                /*IsCpp=*/true, CurNS);
    }
    Out += ">";
    for (int I = 0; I < Adj.PointerDepth; ++I) {
      if (I == 0)
        Out += " ";
      Out += "*";
    }
    return Out;
  }

  return Adj.toCType(/*WinRT=*/true, NsPrefix, IsCpp, CurNS);
}

struct ExpandedAbiParam {
  std::string AttrComment;
  std::string TypeStr;
  std::string Name;
};

static SmallVector<ExpandedAbiParam, 8>
expandWinRTMethodParams(const MIDLUnit &Unit, const std::vector<ParamDecl> &Ps,
                        bool NsPrefix, bool IsCpp, StringRef CurNS) {
  SmallVector<ExpandedAbiParam, 8> Out;
  for (const auto &P : Ps) {
    if (P.Type.IsArray) {
      bool IsOut = P.Attrs.has("out") || P.Attrs.has("retval");
      std::string SizeName = "__" + P.Name + "Size";
      std::string ElemType = formatWinRTAbiType(Unit, P.Type, NsPrefix, IsCpp,
                                                CurNS, /*ExtraPtrs=*/1);
      if (IsOut) {
        Out.push_back({"/* [out] */ ", "UINT32 *", SizeName});
        Out.push_back({formatParamAttrComment(P.Attrs), ElemType, P.Name});
      } else {
        Out.push_back({"/* [in] */ ", "UINT32", SizeName});
        Out.push_back({formatParamAttrComment(P.Attrs), ElemType, P.Name});
      }
    } else {
      Out.push_back({formatParamAttrComment(P.Attrs),
                     formatWinRTAbiType(Unit, P.Type, NsPrefix, IsCpp, CurNS),
                     P.Name});
    }
  }
  return Out;
}

//===----------------------------------------------------------------------===//
// Classic & WinRT C Vtable / COBJMACROS Helpers
//===----------------------------------------------------------------------===//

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
      if (M.Attrs.has("call_as"))
        continue;
      VtblEntry E;
      E.OwnerInterface = Parent->Name;
      E.ReturnType = M.ReturnType.toCType();
      E.MethodName = M.getEffectiveName();
      for (const auto &P : M.Params)
        E.Params.push_back(
            P.IsVariadic ? std::pair<std::string, std::string>{"...", ""}
                         : std::pair<std::string, std::string>{P.Type.toCType(),
                                                               P.Name});
      Out.push_back(std::move(E));
    }
  } else {
    // Unknown external base interface: assume IUnknown-derived.
    collectInheritedVtbl(Unit, "IUnknown", Out, Visited);
  }
}

static void emitCVtblEntries(raw_ostream &OS, StringRef CTypeName,
                             ArrayRef<VtblEntry> Entries) {
  OS << "    typedef struct " << CTypeName << "Vtbl\n";
  OS << "    {\n";
  OS << "        BEGIN_INTERFACE\n\n";
  for (const auto &E : Entries) {
    OS << "        DECLSPEC_XFGVIRT(" << E.OwnerInterface << ", "
       << E.MethodName << ")\n";
    OS << "        " << E.ReturnType << " ( STDMETHODCALLTYPE *" << E.MethodName
       << " )(\n";
    OS << "            " << CTypeName << " * This";
    for (const auto &P : E.Params) {
      if (P.first == "...")
        OS << ",\n            ...";
      else
        OS << ",\n            " << P.first << " " << P.second;
    }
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
    bool HasVar = llvm::any_of(E.Params, [](const auto &P) {
      return P.first == "...";
    });
    if (HasVar)
      continue;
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
      if (M.Attrs.has("call_as"))
        continue;
      VtblEntry E;
      E.OwnerInterface = CTypeName.str();
      E.ReturnType = M.ReturnType.toCType(WinRT, NsPrefix, /*IsCpp=*/false,
                                          Itf.Namespace);
      E.MethodName = M.getEffectiveName();
      if (WinRT) {
        auto Expanded = expandWinRTMethodParams(Unit, M.Params, NsPrefix,
                                                /*IsCpp=*/false, Itf.Namespace);
        for (const auto &EP : Expanded)
          E.Params.push_back({EP.TypeStr, EP.Name});
      } else {
        for (const auto &P : M.Params)
          E.Params.push_back(
              P.IsVariadic ? std::pair<std::string, std::string>{"...", ""}
                           : std::pair<std::string, std::string>{
                                 P.Type.toCType(), P.Name});
      }
      Entries.push_back(std::move(E));
    }
  }

  emitCVtblEntries(OS, CTypeName, Entries);
}

//===----------------------------------------------------------------------===//
// Classic COM / RPC Header Emitter
//===----------------------------------------------------------------------===//

static void emitClassicEnum(raw_ostream &OS, const EnumDecl &ED) {
  if (ED.IsImported)
    return;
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

static void emitClassicStructFields(raw_ostream &OS, const StructDecl &SD,
                                    unsigned Indent) {
  std::string Pad(Indent, ' ');
  for (const auto &F : SD.Fields) {
    if (F.NestedStruct) {
      StringRef Kw = F.NestedStruct->IsUnion ? "union" : "struct";
      OS << Pad << Kw;
      if (!F.NestedStruct->Name.empty())
        OS << " " << F.NestedStruct->Name;
      OS << "\n" << Pad << "{\n";
      emitClassicStructFields(OS, *F.NestedStruct, Indent + 4);
      OS << Pad << "}";
      if (!F.Name.empty())
        OS << " " << F.Name;
      emitArrayDims(OS, F.Type);
      OS << ";\n";
      continue;
    }
    if (F.NestedEnum) {
      OS << Pad << "enum";
      if (!F.NestedEnum->Name.empty())
        OS << " " << F.NestedEnum->Name;
      OS << "\n" << Pad << "{\n";
      for (size_t EI = 0; EI < F.NestedEnum->Values.size(); ++EI) {
        const auto &V = F.NestedEnum->Values[EI];
        OS << Pad << "    " << V.Name << " = " << V.Value;
        if (EI + 1 < F.NestedEnum->Values.size())
          OS << ",";
        OS << "\n";
      }
      OS << Pad << "}";
      if (!F.Name.empty())
        OS << " " << F.Name;
      emitArrayDims(OS, F.Type);
      OS << ";\n";
      continue;
    }
    OS << Pad << F.Type.toCType() << " " << F.Name;
    emitArrayDims(OS, F.Type);
    if (F.BitWidth >= 0)
      OS << " : " << F.BitWidth;
    OS << ";\n";
  }
}

static void emitClassicStruct(raw_ostream &OS, const StructDecl &SD) {
  if (SD.IsImported)
    return;
  std::string Tag = SD.Name.empty() ? SD.TypedefName : SD.Name;
  std::string Alias = SD.effectiveName();

  if (SD.IsEncapsulatedUnion) {
    if (!SD.TypedefName.empty())
      OS << "typedef ";
    OS << "struct " << Tag << "\n{\n";
    OS << "    " << SD.SwitchType.toCType() << " "
       << (SD.SwitchName.empty() ? "disc" : SD.SwitchName) << ";\n";
    OS << "    union\n    {\n";
    emitClassicStructFields(OS, SD, 8);
    OS << "    } " << (SD.UnionMemberName.empty() ? "tagged_union"
                                                  : SD.UnionMemberName)
       << ";\n";
    OS << "}";
    if (!SD.TypedefName.empty())
      OS << " " << Alias;
    OS << ";\n\n";
    return;
  }

  StringRef Kw = SD.IsUnion ? "union" : "struct";
  if (!SD.TypedefName.empty())
    OS << "typedef ";
  OS << Kw << " " << Tag << "\n{\n";
  emitClassicStructFields(OS, SD, 4);
  OS << "}";
  if (!SD.TypedefName.empty())
    OS << " " << Alias;
  OS << ";\n\n";
}

static void emitClassicTypedef(raw_ostream &OS, const TypedefDecl &TD) {
  if (TD.IsImported)
    return;
  if (TD.IsFuncPtr) {
    OS << "typedef " << TD.Underlying.toCType() << " (";
    if (!TD.CallConv.empty())
      OS << TD.CallConv << " ";
    OS << "*" << TD.Name << ")(";
    if (TD.FuncParams.empty()) {
      OS << "void";
    } else {
      for (size_t I = 0; I < TD.FuncParams.size(); ++I) {
        if (I > 0)
          OS << ", ";
        OS << TD.FuncParams[I].Type.toCType() << " " << TD.FuncParams[I].Name;
      }
    }
    OS << ");\n\n";
    return;
  }
  OS << "typedef " << TD.Underlying.toCType() << " " << TD.Name;
  emitArrayDims(OS, TD.Underlying);
  OS << ";\n\n";
}

static void emitClassicConst(raw_ostream &OS, const ConstDecl &CD) {
  if (CD.IsImported)
    return;
  OS << "#define " << CD.Name << " ( " << CD.ValueExpr << " )\n\n";
}

static void emitClassicModule(raw_ostream &OS, const ModuleDecl &Mod) {
  if (Mod.IsImported)
    return;
  for (const auto &C : Mod.Constants)
    emitClassicConst(OS, C);
}

static void emitClassicInterface(raw_ostream &OS, const MIDLUnit &Unit,
                                 const InterfaceDecl &Itf,
                                 const MidlOptions &Opts) {
  if (Itf.IsImported || Itf.IsForwardDecl)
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
          if (P.IsVariadic)
            OS << "    ...";
          else {
            OS << "    " << formatParamAttrComment(P.Attrs) << P.Type.toCType()
               << " " << P.Name;
            emitArrayDims(OS, P.Type);
          }
          if (I + 1 < M.Params.size())
            OS << ",\n";
        }
      }
      OS << ");\n\n";
    }
    if (Itf.HandleKind == RpcHandleKind::Implicit &&
        !Itf.ImplicitHandleName.empty()) {
      OS << "extern "
         << (Itf.ImplicitHandleType.empty() ? "handle_t"
                                            : Itf.ImplicitHandleType)
         << " " << Itf.ImplicitHandleName << ";\n\n";
    }
    OS << "extern RPC_IF_HANDLE " << Itf.Name << "_v" << Maj << "_" << Min
       << "_c_ifspec;\n";
    OS << "extern RPC_IF_HANDLE " << Itf.Name << "_v" << Maj << "_" << Min
       << "_s_ifspec;\n";
    OS << "#endif /* __" << Itf.Name << "_INTERFACE_DEFINED__ */\n\n";
    return;
  }

  std::string GuidSym = (Itf.IsDispInterface ? "DIID_" : "IID_") + Itf.Name;
  emitGuidDecl(OS, "IID", GuidSym, Itf.Attrs.getUuid(), Opts.DefineGuids);
  OS << "\n";

  std::string UuidStr =
      Itf.Attrs.getUuid() ? Itf.Attrs.getUuid()->formatCanonical(/*Upper=*/false)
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
      if (M.Attrs.has("call_as"))
        continue;
      OS << "        virtual " << M.ReturnType.toCType()
         << " STDMETHODCALLTYPE " << M.getEffectiveName() << "(";
      if (M.Params.empty()) {
        OS << " void";
      } else {
        OS << "\n";
        for (size_t I = 0; I < M.Params.size(); ++I) {
          const auto &P = M.Params[I];
          if (P.IsVariadic)
            OS << "            ...";
          else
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
  if (CC.IsImported)
    return;
  emitGuidDecl(OS, "CLSID", "CLSID_" + CC.Name, CC.Attrs.getUuid(),
               Opts.DefineGuids);
  OS << "\n#ifdef __cplusplus\n";
  if (auto G = CC.Attrs.getUuid()) {
    OS << "class DECLSPEC_UUID(\"" << G->formatCanonical(/*Upper=*/false)
       << "\")\n";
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
    if (Itf.IsImported || !Itf.isObjectInterface() ||
        !EmittedFwd.insert(Itf.Name).second)
      return;
    OS << "#ifndef __" << Itf.Name << "_FWD_DEFINED__\n";
    OS << "#define __" << Itf.Name << "_FWD_DEFINED__\n";
    OS << "typedef interface " << Itf.Name << " " << Itf.Name << ";\n";
    OS << "#endif /* __" << Itf.Name << "_FWD_DEFINED__ */\n\n";
  };
  auto emitCCFwd = [&](const CoClassDecl &CC) {
    if (CC.IsImported || !EmittedFwd.insert(CC.Name).second)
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
      if (!Unit.CppQuotes[Item.Index].IsImported)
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
    case TopLevelKind::Module:
      emitClassicModule(OS, Unit.Modules[Item.Index]);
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
      for (const auto &M : Lib.Modules)
        emitClassicModule(OS, M);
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

  // Emit user-marshal prototypes (BSTR / VARIANT / HWND / LPSAFEARRAY /
  // [wire_marshal] / [user_marshal]) and [context_handle] rundown prototypes.
  StringSet<> UserMarshalTypes;
  std::vector<std::string> UserMarshalOrder;
  auto addUserMarshal = [&](StringRef Name) {
    if (!Name.empty() && UserMarshalTypes.insert(Name).second)
      UserMarshalOrder.push_back(Name.str());
  };

  std::vector<std::string> ContextHandleTypes;
  StringSet<> ContextHandleSeen;
  auto scanTypedefs = [&](const std::vector<TypedefDecl> &TDs) {
    for (const auto &TD : TDs) {
      if (TD.IsImported)
        continue;
      if (TD.Attrs.has("context_handle") &&
          ContextHandleSeen.insert(TD.Name).second)
        ContextHandleTypes.push_back(TD.Name);
      if (TD.Attrs.has("wire_marshal"))
        addUserMarshal(TD.Name);
      if (auto Local = TD.Attrs.getFirstArg("user_marshal"))
        addUserMarshal(*Local);
    }
  };
  scanTypedefs(Unit.Typedefs);
  for (const auto &L : Unit.Libraries)
    scanTypedefs(L.Typedefs);

  auto scanParams = [&](const InterfaceDecl &Itf) {
    if (Itf.IsImported)
      return;
    for (const auto &M : Itf.Methods) {
      for (const auto &P : M.Params) {
        if (P.Type.IsSafeArray)
          addUserMarshal("LPSAFEARRAY");
        else if (P.Type.BaseName == "BSTR" || P.Type.BaseName == "VARIANT" ||
                 P.Type.BaseName == "HWND")
          addUserMarshal(P.Type.BaseName);
      }
    }
  };
  for (const auto &I : Unit.Interfaces)
    scanParams(I);
  for (const auto &L : Unit.Libraries)
    for (const auto &I : L.Interfaces)
      scanParams(I);

  bool EmitNdr64Protos =
      getPointerSize(Opts.Env) == 8 &&
      (StringRef(Opts.Protocol).equals_insensitive("all") ||
       StringRef(Opts.Protocol).equals_insensitive("ndr64"));

  OS << "/* Additional Prototypes for ALL interfaces */\n\n";
  for (const auto &T : UserMarshalOrder) {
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
  if (EmitNdr64Protos) {
    for (const auto &T : UserMarshalOrder) {
      OS << "unsigned long             __RPC_USER  " << T
         << "_UserSize64(     unsigned long *, unsigned long            , " << T
         << " * );\n";
      OS << "unsigned char * __RPC_USER  " << T
         << "_UserMarshal64(  unsigned long *, unsigned char *, " << T
         << " * );\n";
      OS << "unsigned char * __RPC_USER  " << T
         << "_UserUnmarshal64(unsigned long *, unsigned char *, " << T
         << " * );\n";
      OS << "void                      __RPC_USER  " << T
         << "_UserFree64(     unsigned long *, " << T << " * );\n\n";
    }
  }
  for (const auto &Ctx : ContextHandleTypes)
    OS << "void __RPC_USER " << Ctx << "_rundown( " << Ctx << " );\n\n";
  OS << "/* end of Additional Prototypes */\n\n";

  OS << "#ifdef __cplusplus\n}\n#endif\n\n";
  OS << "#endif /* " << Guard << " */\n";
  return Buf;
}

//===----------------------------------------------------------------------===//
// WinRT Header Emitter
//===----------------------------------------------------------------------===//

static void scanWinRTExternalIncludes(const MIDLUnit &Unit,
                                      bool &NeedsWinFound,
                                      bool &NeedsWinFoundColl,
                                      std::vector<std::string> &CGenericNames,
                                      bool NsPrefix) {
  StringSet<> SeenGenerics;
  auto scanType = [&](const TypeRef &T, StringRef CurNS, auto &&Self) -> void {
    StringRef B = T.BaseName;
    if (B.starts_with("Windows.Foundation.Collections.")) {
      NeedsWinFound = true;
      NeedsWinFoundColl = true;
    } else if (B.starts_with("Windows.Foundation.")) {
      NeedsWinFound = true;
    }
    if (!T.GenericArgs.empty()) {
      TypeRef NoPtr = T;
      NoPtr.PointerDepth = 0;
      NoPtr.IsArray = false;
      std::string Mangled = NoPtr.toCType(/*WinRT=*/true, NsPrefix,
                                          /*IsCpp=*/false, CurNS);
      if (SeenGenerics.insert(Mangled).second)
        CGenericNames.push_back(std::move(Mangled));
      for (const auto &Arg : T.GenericArgs)
        Self(Arg, CurNS, Self);
    }
  };

  for (const auto &Itf : Unit.Interfaces) {
    if (Itf.IsImported)
      continue;
    for (const auto &M : Itf.Methods) {
      scanType(M.ReturnType, Itf.Namespace, scanType);
      for (const auto &P : M.Params)
        scanType(P.Type, Itf.Namespace, scanType);
    }
  }
  for (const auto &Del : Unit.Delegates) {
    if (Del.IsImported)
      continue;
    scanType(Del.ReturnType, Del.Namespace, scanType);
    for (const auto &P : Del.Params)
      scanType(P.Type, Del.Namespace, scanType);
  }
}

static std::string emitWinRTHeader(const MIDLUnit &Unit,
                                   const MidlOptions &Opts,
                                   StringRef HeaderBasename) {
  std::string Buf;
  raw_string_ostream OS(Buf);

  std::string Guard = "__" + sanitizeGuard(HeaderBasename) + "__";
  bool NeedsWinFound = false;
  bool NeedsWinFoundColl = false;
  std::vector<std::string> CGenericNames;
  scanWinRTExternalIncludes(Unit, NeedsWinFound, NeedsWinFoundColl,
                            CGenericNames, Opts.NsPrefix);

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
  if (NeedsWinFound)
    OS << "#include <windows.foundation.h>\n";
  if (NeedsWinFoundColl)
    OS << "#include <windows.foundation.collections.h>\n";
  for (const auto &Imp : Unit.Imports) {
    SmallString<128> HPath(Imp);
    sys::path::replace_extension(HPath, ".h");
    OS << "#include \"" << HPath << "\"\n";
  }
  OS << "\n";

  // ===================== C++ ABI Section =====================
  OS << "#if defined(__cplusplus) && !defined(CINTERFACE)\n\n";

  // Forward declarations (delegates + interfaces)
  OS << "/* Forward Declarations */\n";
  StringSet<> FwdDone;
  auto emitCppFwd = [&](StringRef NS, StringRef IName) {
    std::string Mangled = mangleWinRTName(NS, IName, Opts.NsPrefix);
    if (!FwdDone.insert(Mangled).second)
      return;
    OS << "#ifndef __" << Mangled << "_FWD_DEFINED__\n";
    OS << "#define __" << Mangled << "_FWD_DEFINED__\n";
    openNamespaces(OS, NS, Opts.NsPrefix);
    OS << "    interface " << IName << ";\n";
    closeNamespaces(OS, NS, Opts.NsPrefix);
    OS << "#define " << Mangled << " "
       << cppQualifiedName(NS, IName, Opts.NsPrefix) << "\n";
    OS << "#endif /* __" << Mangled << "_FWD_DEFINED__ */\n\n";
  };

  for (const auto &Del : Unit.Delegates)
    if (!Del.IsImported)
      emitCppFwd(Del.Namespace, "I" + Del.Name);
  for (const auto &Itf : Unit.Interfaces)
    if (!Itf.IsImported)
      emitCppFwd(Itf.Namespace, Itf.Name);

  for (const auto &C : Unit.CppQuotes)
    if (!C.IsImported)
      OS << C.Text << "\n";

  // Enums
  for (const auto &ED : Unit.Enums) {
    if (ED.IsImported)
      continue;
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
    if (SD.IsImported)
      continue;
    std::string Name = SD.effectiveName();
    openNamespaces(OS, SD.Namespace, Opts.NsPrefix);
    OS << "struct " << Name << "\n{\n";
    for (const auto &F : SD.Fields) {
      OS << "    "
         << formatWinRTAbiType(Unit, F.Type, Opts.NsPrefix, /*IsCpp=*/true,
                               SD.Namespace)
         << " " << F.Name << ";\n";
    }
    OS << "};\n";
    closeNamespaces(OS, SD.Namespace, Opts.NsPrefix);
    OS << "\n";
  }

  // Delegates (C++ ABI: I<DelegateName> : public IUnknown)
  for (const auto &Del : Unit.Delegates) {
    if (Del.IsImported)
      continue;
    std::string IName = "I" + Del.Name;
    std::string Mangled = mangleWinRTName(Del.Namespace, IName, Opts.NsPrefix);
    std::string UuidStr =
        Del.Attrs.getUuid()
            ? Del.Attrs.getUuid()->formatCanonical(/*Upper=*/false)
            : "00000000-0000-0000-0000-000000000000";
    if (!Del.SeedComment.empty())
      OS << "/* Interface IID generation seed: " << Del.SeedComment << " */\n";
    OS << "#if !defined(__" << Mangled << "_INTERFACE_DEFINED__)\n";
    OS << "#define __" << Mangled << "_INTERFACE_DEFINED__\n";
    openNamespaces(OS, Del.Namespace, Opts.NsPrefix);
    OS << "MIDL_INTERFACE(\"" << UuidStr << "\")\n";
    OS << IName << " : public IUnknown\n";
    OS << "{\npublic:\n";
    OS << "    virtual HRESULT STDMETHODCALLTYPE Invoke(";
    std::vector<ParamDecl> InvParams = Del.Params;
    if (!Del.ReturnType.BaseName.empty() && Del.ReturnType.BaseName != "void" &&
        Del.ReturnType.BaseName != "HRESULT") {
      ParamDecl RetP;
      RetP.Attrs.Items.push_back({"out", {}, Del.Loc});
      RetP.Attrs.Items.push_back({"retval", {}, Del.Loc});
      RetP.Type = Del.ReturnType;
      RetP.Type.PointerDepth += 1;
      RetP.Name = "result";
      InvParams.push_back(std::move(RetP));
    }
    auto Expanded = expandWinRTMethodParams(Unit, InvParams, Opts.NsPrefix,
                                            /*IsCpp=*/true, Del.Namespace);
    for (size_t I = 0; I < Expanded.size(); ++I) {
      if (I > 0)
        OS << ", ";
      OS << Expanded[I].AttrComment << Expanded[I].TypeStr << " "
         << Expanded[I].Name;
    }
    OS << ") = 0;\n";
    OS << "};\n";
    OS << "MIDL_CONST_ID IID & IID_" << IName << " = __uuidof(" << IName
       << ");\n";
    closeNamespaces(OS, Del.Namespace, Opts.NsPrefix);
    emitGuidDecl(OS, "IID", "IID_" + Mangled, Del.Attrs.getUuid(),
                 Opts.DefineGuids);
    OS << "#endif /* __" << Mangled << "_INTERFACE_DEFINED__ */\n\n";
  }

  // Runtimeclass forward class decls
  for (const auto &RC : Unit.RuntimeClasses) {
    if (RC.IsImported || RC.IsForwardDecl)
      continue;
    openNamespaces(OS, RC.Namespace, Opts.NsPrefix);
    OS << "class " << RC.Name << ";\n";
    closeNamespaces(OS, RC.Namespace, Opts.NsPrefix);
    OS << "\n";
  }

  // Interfaces
  for (const auto &Itf : Unit.Interfaces) {
    if (Itf.IsImported || Itf.IsForwardDecl)
      continue;
    std::string Mangled = mangleWinRTName(Itf.Namespace, Itf.Name, Opts.NsPrefix);
    std::string Flat = flatWinRTName(Itf.Namespace, Itf.Name);
    std::string FullName =
        Itf.Namespace.empty() ? Itf.Name : (Itf.Namespace + "." + Itf.Name);
    std::string UuidStr =
        Itf.Attrs.getUuid()
            ? Itf.Attrs.getUuid()->formatCanonical(/*Upper=*/false)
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
      auto Expanded = expandWinRTMethodParams(Unit, M.Params, Opts.NsPrefix,
                                              /*IsCpp=*/true, Itf.Namespace);
      for (size_t I = 0; I < Expanded.size(); ++I) {
        if (I > 0)
          OS << ", ";
        OS << Expanded[I].AttrComment << Expanded[I].TypeStr << " "
           << Expanded[I].Name;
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
    if (RC.IsImported || RC.IsForwardDecl)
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

  // Forward declarations for delegates, interfaces, and C parameterized generics.
  StringSet<> CFwdDone;
  auto emitCFwd = [&](StringRef Mangled) {
    if (!CFwdDone.insert(Mangled).second)
      return;
    OS << "#ifndef __" << Mangled << "_FWD_DEFINED__\n";
    OS << "#define __" << Mangled << "_FWD_DEFINED__\n";
    OS << "typedef interface " << Mangled << " " << Mangled << ";\n";
    OS << "#endif /* __" << Mangled << "_FWD_DEFINED__ */\n\n";
  };
  for (const auto &Del : Unit.Delegates)
    if (!Del.IsImported)
      emitCFwd(mangleWinRTName(Del.Namespace, "I" + Del.Name, Opts.NsPrefix));
  for (const auto &Itf : Unit.Interfaces)
    if (!Itf.IsImported)
      emitCFwd(mangleWinRTName(Itf.Namespace, Itf.Name, Opts.NsPrefix));
  for (const std::string &GenericName : CGenericNames)
    emitCFwd(GenericName);

  // C ABI Enums (typedef enum so struct fields & method params compile cleanly
  // under MSVC /TC /DCINTERFACE).
  for (const auto &ED : Unit.Enums) {
    if (ED.IsImported)
      continue;
    std::string Name = ED.effectiveName();
    std::string Mangled = mangleWinRTName(ED.Namespace, Name, Opts.NsPrefix);
    OS << "typedef enum " << Mangled << "\n{\n";
    for (const auto &V : ED.Values) {
      std::string EName = StringRef(V.Name).starts_with(Name + "_")
                              ? V.Name
                              : (Name + "_" + V.Name);
      OS << "    " << EName << " = " << V.Value << ",\n";
    }
    OS << "} " << Mangled << ";\n\n";
  }

  // C ABI Structs (typedef struct for /TC /DCINTERFACE compatibility).
  for (const auto &SD : Unit.Structs) {
    if (SD.IsImported)
      continue;
    std::string Name = SD.effectiveName();
    std::string Mangled = mangleWinRTName(SD.Namespace, Name, Opts.NsPrefix);
    OS << "typedef struct " << Mangled << "\n{\n";
    for (const auto &F : SD.Fields) {
      OS << "    "
         << formatWinRTAbiType(Unit, F.Type, Opts.NsPrefix, /*IsCpp=*/false,
                               SD.Namespace)
         << " " << F.Name << ";\n";
    }
    OS << "} " << Mangled << ";\n\n";
  }

  // C ABI Delegates
  for (const auto &Del : Unit.Delegates) {
    if (Del.IsImported)
      continue;
    std::string IName = "I" + Del.Name;
    std::string Mangled = mangleWinRTName(Del.Namespace, IName, Opts.NsPrefix);
    OS << "#if !defined(__" << Mangled << "_INTERFACE_DEFINED__)\n";
    OS << "#define __" << Mangled << "_INTERFACE_DEFINED__\n";
    std::vector<VtblEntry> Entries;
    std::set<std::string> Visited;
    collectInheritedVtbl(Unit, "IUnknown", Entries, Visited);
    VtblEntry InvE;
    InvE.OwnerInterface = Mangled;
    InvE.ReturnType = "HRESULT";
    InvE.MethodName = "Invoke";
    std::vector<ParamDecl> InvParams = Del.Params;
    if (!Del.ReturnType.BaseName.empty() && Del.ReturnType.BaseName != "void" &&
        Del.ReturnType.BaseName != "HRESULT") {
      ParamDecl RetP;
      RetP.Attrs.Items.push_back({"out", {}, Del.Loc});
      RetP.Attrs.Items.push_back({"retval", {}, Del.Loc});
      RetP.Type = Del.ReturnType;
      RetP.Type.PointerDepth += 1;
      RetP.Name = "result";
      InvParams.push_back(std::move(RetP));
    }
    auto Expanded = expandWinRTMethodParams(Unit, InvParams, Opts.NsPrefix,
                                            /*IsCpp=*/false, Del.Namespace);
    for (const auto &EP : Expanded)
      InvE.Params.push_back({EP.TypeStr, EP.Name});
    Entries.push_back(std::move(InvE));
    emitCVtblEntries(OS, Mangled, Entries);
    emitGuidDecl(OS, "IID", "IID_" + Mangled, Del.Attrs.getUuid(),
                 Opts.DefineGuids);
    OS << "#endif\n\n";
  }

  // C ABI Interfaces
  for (const auto &Itf : Unit.Interfaces) {
    if (Itf.IsImported || Itf.IsForwardDecl)
      continue;
    std::string Mangled = mangleWinRTName(Itf.Namespace, Itf.Name, Opts.NsPrefix);
    std::string Flat = flatWinRTName(Itf.Namespace, Itf.Name);
    std::string FullName =
        Itf.Namespace.empty() ? Itf.Name : (Itf.Namespace + "." + Itf.Name);
    OS << "#if !defined(__" << Mangled << "_INTERFACE_DEFINED__)\n";
    OS << "#define __" << Mangled << "_INTERFACE_DEFINED__\n";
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
    if (Itf.IsImported || Itf.IsForwardDecl || !Itf.isObjectInterface())
      return;
    auto G = Itf.Attrs.getUuid();
    if (!G)
      return;
    std::string Sym;
    if (Opts.WinRT)
      Sym = "IID_" + mangleWinRTName(Itf.Namespace, Itf.Name, Opts.NsPrefix);
    else
      Sym = (Itf.IsDispInterface ? "DIID_" : "IID_") + Itf.Name;
    OS << "MIDL_DEFINE_GUID(IID, " << Sym << ","
       << G->formatMacroArgs(/*Upper=*/false) << ");\n\n";
  };

  if (Opts.WinRT) {
    for (const auto &Del : Unit.Delegates) {
      if (Del.IsImported)
        continue;
      if (auto G = Del.Attrs.getUuid()) {
        std::string Sym =
            "IID_" + mangleWinRTName(Del.Namespace, "I" + Del.Name, Opts.NsPrefix);
        OS << "MIDL_DEFINE_GUID(IID, " << Sym << ","
           << G->formatMacroArgs(/*Upper=*/false) << ");\n\n";
      }
    }
  }

  for (const auto &Itf : Unit.Interfaces)
    emitItfGuid(Itf);
  for (const auto &CC : Unit.CoClasses) {
    if (CC.IsImported)
      continue;
    if (auto G = CC.Attrs.getUuid())
      OS << "MIDL_DEFINE_GUID(CLSID, CLSID_" << CC.Name << ","
         << G->formatMacroArgs(/*Upper=*/false) << ");\n\n";
  }
  for (const auto &Lib : Unit.Libraries) {
    if (auto G = Lib.Attrs.getUuid())
      OS << "MIDL_DEFINE_GUID(IID, LIBID_" << Lib.Name << ","
         << G->formatMacroArgs(/*Upper=*/false) << ");\n\n";
    for (const auto &Itf : Lib.Interfaces)
      emitItfGuid(Itf);
    for (const auto &CC : Lib.CoClasses) {
      if (auto G = CC.Attrs.getUuid())
        OS << "MIDL_DEFINE_GUID(CLSID, CLSID_" << CC.Name << ","
           << G->formatMacroArgs(/*Upper=*/false) << ");\n\n";
    }
  }

  OS << "#undef MIDL_DEFINE_GUID\n\n";
  OS << "#ifdef __cplusplus\n}\n#endif\n";
  return Buf;
}
