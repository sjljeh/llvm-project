//===- MIDLWinMDEmitter.cpp - WinRT .winmd metadata emitter ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MIDLAST.h"

#include "llvm/ADT/StringMap.h"
#include "llvm/Object/WinMD.h"
#include "llvm/Support/Endian.h"

#include <map>

using namespace llvm;
using namespace llvm::midl;
using namespace llvm::object::winmd;
using namespace llvm::support::endian;

namespace {

static void pushU16(SmallVectorImpl<uint8_t> &Out, uint16_t V) {
  uint8_t B[2];
  write16le(B, V);
  Out.append(B, B + 2);
}

static void pushU32(SmallVectorImpl<uint8_t> &Out, uint32_t V) {
  uint8_t B[4];
  write32le(B, V);
  Out.append(B, B + 4);
}

static void pushSerString(SmallVectorImpl<uint8_t> &Out, StringRef S) {
  encodeCompressedUInt(static_cast<uint32_t>(S.size()), Out);
  Out.append(S.bytes_begin(), S.bytes_end());
}

struct TypeInfoEntry {
  uint32_t TypeDefIdx = 0; // 1-based TypeDef
  bool IsValueType = false;
};

class WinMDEmitter {
public:
  WinMDEmitter(const MIDLUnit &Unit, StringRef AssemblyName)
      : Unit(Unit), AssemblyName(AssemblyName.str()) {}

  std::vector<uint8_t> emit() {
    Builder.setModule(AssemblyName + ".winmd");
    Builder.setAssembly(AssemblyName, 255, 255, 255, 255,
                        afContentType_WindowsRuntime);

    MscorlibAR = Builder.addAssemblyRef("mscorlib", 255, 255, 255, 255, 0);
    WinFoundAR = Builder.addAssemblyRef("Windows.Foundation", 255, 255, 255,
                                        255, afContentType_WindowsRuntime);

    MscorlibScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                     TableId::AssemblyRef, MscorlibAR);
    WinFoundScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                     TableId::AssemblyRef, WinFoundAR);

    SysObjectTR = Builder.addTypeRef(MscorlibScope, "System", "Object");
    SysValueTypeTR = Builder.addTypeRef(MscorlibScope, "System", "ValueType");
    SysEnumTR = Builder.addTypeRef(MscorlibScope, "System", "Enum");
    SysTypeTR = Builder.addTypeRef(MscorlibScope, "System", "Type");
    SysDelegateTR =
        Builder.addTypeRef(MscorlibScope, "System", "MulticastDelegate");
    SysGuidTR = Builder.addTypeRef(MscorlibScope, "System", "Guid");

    EventTokenTR =
        Builder.addTypeRef(WinFoundScope, "Windows.Foundation",
                           "EventRegistrationToken");

    // Metadata attribute TypeRefs & constructor MemberRefs.
    initMetadataAttributes();

    // Row 1: <Module>
    Builder.addTypeDef(0, "", "<Module>", 0);

    // Pre-register TypeDef row indices in exact emission order so forward
    // references inside signatures & ExclusiveTo / InterfaceImpl work cleanly!
    uint32_t NextTD = 2;
    auto registerType = [&](StringRef NS, StringRef Name, bool IsVal) {
      std::string Full = NS.empty() ? Name.str() : (NS + "." + Name).str();
      uint32_t Idx = NextTD++;
      LocalTypes[Full] = {Idx, IsVal};
      if (!LocalTypes.count(Name))
        LocalTypes[Name] = {Idx, IsVal};
    };

    for (const auto &E : Unit.Enums)
      registerType(E.Namespace, E.effectiveName(), true);
    for (const auto &S : Unit.Structs)
      registerType(S.Namespace, S.effectiveName(), true);
    for (const auto &I : Unit.Interfaces)
      if (!I.IsForwardDecl)
        registerType(I.Namespace, I.Name, false);
    for (const auto &D : Unit.Delegates)
      registerType(D.Namespace, D.Name, false);
    for (const auto &RC : Unit.RuntimeClasses)
      if (!RC.IsForwardDecl)
        registerType(RC.Namespace, RC.Name, false);

    // Emit TypeDefs in matching order!
    for (const auto &E : Unit.Enums)
      emitEnum(E);
    for (const auto &S : Unit.Structs)
      emitStruct(S);
    for (const auto &I : Unit.Interfaces)
      if (!I.IsForwardDecl)
        emitInterface(I);
    for (const auto &D : Unit.Delegates)
      emitDelegate(D);
    for (const auto &RC : Unit.RuntimeClasses)
      if (!RC.IsForwardDecl)
        emitRuntimeClass(RC);

    WriteOptions WOpts;
    WOpts.VersionString = "WindowsRuntime 1.4";
    return Builder.serializePE(WOpts);
  }

private:
  const MIDLUnit &Unit;
  std::string AssemblyName;
  WinMDBuilder Builder;

  uint32_t MscorlibAR = 0;
  uint32_t WinFoundAR = 0;
  uint32_t MscorlibScope = 0;
  uint32_t WinFoundScope = 0;

  uint32_t SysObjectTR = 0;
  uint32_t SysValueTypeTR = 0;
  uint32_t SysEnumTR = 0;
  uint32_t SysTypeTR = 0;
  uint32_t SysDelegateTR = 0;
  uint32_t SysGuidTR = 0;
  uint32_t EventTokenTR = 0;

  // Attribute constructor CustomAttributeType coded indices.
  uint32_t VersionAttrCtor = 0;
  uint32_t GuidAttrCtor = 0;
  uint32_t ExclusiveToAttrCtor = 0;
  uint32_t DefaultAttrCtor = 0;
  uint32_t ActivatableVerAttrCtor = 0;
  uint32_t ThreadingAttrCtor = 0;
  uint32_t MarshalingAttrCtor = 0;
  uint32_t FlagsAttrCtor = 0;

  StringMap<TypeInfoEntry> LocalTypes;
  // Map (InterfaceName, EffectiveMethodName) -> MethodDef 1-based row index
  std::map<std::pair<std::string, std::string>, uint32_t> InterfaceMethods;

  uint32_t addAttrCtor(StringRef AttrName, ArrayRef<uint8_t> Sig) {
    uint32_t TR =
        Builder.addTypeRef(WinFoundScope, "Windows.Foundation.Metadata",
                           AttrName);
    uint32_t MR = Builder.addMemberRef(
        encodeCodedIndex(CodedIndexKind::MemberRefParent, TableId::TypeRef, TR),
        ".ctor", Sig);
    return encodeCodedIndex(CodedIndexKind::CustomAttributeType,
                            TableId::MemberRef, MR);
  }

  void initMetadataAttributes() {
    // VersionAttribute(uint32)
    {
      uint8_t Sig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 1, ELEMENT_TYPE_VOID,
                       ELEMENT_TYPE_U4};
      VersionAttrCtor = addAttrCtor("VersionAttribute", Sig);
    }
    // GuidAttribute(uint32, uint16, uint16, uint8 x 8)
    {
      uint8_t Sig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS,
                       11,
                       ELEMENT_TYPE_VOID,
                       ELEMENT_TYPE_U4,
                       ELEMENT_TYPE_U2,
                       ELEMENT_TYPE_U2,
                       ELEMENT_TYPE_U1,
                       ELEMENT_TYPE_U1,
                       ELEMENT_TYPE_U1,
                       ELEMENT_TYPE_U1,
                       ELEMENT_TYPE_U1,
                       ELEMENT_TYPE_U1,
                       ELEMENT_TYPE_U1,
                       ELEMENT_TYPE_U1};
      GuidAttrCtor = addAttrCtor("GuidAttribute", Sig);
    }
    // ExclusiveToAttribute(System.Type)
    {
      SmallVector<uint8_t, 16> Sig;
      Sig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS);
      Sig.push_back(1);
      Sig.push_back(ELEMENT_TYPE_VOID);
      Sig.push_back(ELEMENT_TYPE_CLASS);
      encodeCompressedUInt(encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                            TableId::TypeRef, SysTypeTR),
                           Sig);
      ExclusiveToAttrCtor = addAttrCtor("ExclusiveToAttribute", Sig);
    }
    // DefaultAttribute()
    {
      uint8_t Sig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 0, ELEMENT_TYPE_VOID};
      DefaultAttrCtor = addAttrCtor("DefaultAttribute", Sig);
    }
    // ActivatableAttribute(uint32)
    {
      uint8_t Sig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 1, ELEMENT_TYPE_VOID,
                       ELEMENT_TYPE_U4};
      ActivatableVerAttrCtor = addAttrCtor("ActivatableAttribute", Sig);
    }
    // ThreadingAttribute(ThreadingModel)
    {
      uint32_t TM = Builder.addTypeRef(
          WinFoundScope, "Windows.Foundation.Metadata", "ThreadingModel");
      SmallVector<uint8_t, 16> Sig;
      Sig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS);
      Sig.push_back(1);
      Sig.push_back(ELEMENT_TYPE_VOID);
      Sig.push_back(ELEMENT_TYPE_VALUETYPE);
      encodeCompressedUInt(encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                            TableId::TypeRef, TM),
                           Sig);
      ThreadingAttrCtor = addAttrCtor("ThreadingAttribute", Sig);
    }
    // MarshalingBehaviorAttribute(MarshalingType)
    {
      uint32_t MT = Builder.addTypeRef(
          WinFoundScope, "Windows.Foundation.Metadata", "MarshalingType");
      SmallVector<uint8_t, 16> Sig;
      Sig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS);
      Sig.push_back(1);
      Sig.push_back(ELEMENT_TYPE_VOID);
      Sig.push_back(ELEMENT_TYPE_VALUETYPE);
      encodeCompressedUInt(encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                            TableId::TypeRef, MT),
                           Sig);
      MarshalingAttrCtor = addAttrCtor("MarshalingBehaviorAttribute", Sig);
    }
    // System.FlagsAttribute()
    {
      uint32_t FA = Builder.addTypeRef(MscorlibScope, "System", "FlagsAttribute");
      uint8_t Sig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 0, ELEMENT_TYPE_VOID};
      uint32_t MR = Builder.addMemberRef(
          encodeCodedIndex(CodedIndexKind::MemberRefParent, TableId::TypeRef, FA),
          ".ctor", Sig);
      FlagsAttrCtor = encodeCodedIndex(CodedIndexKind::CustomAttributeType,
                                       TableId::MemberRef, MR);
    }
  }

  void emitVersionAttr(TableId ParentTbl, uint32_t ParentRow, uint32_t Ver) {
    SmallVector<uint8_t, 8> Blob;
    pushU16(Blob, 0x0001); // prolog
    pushU32(Blob, Ver);
    pushU16(Blob, 0x0000); // NumNamed
    Builder.addCustomAttribute(
        encodeCodedIndex(CodedIndexKind::HasCustomAttribute, ParentTbl,
                         ParentRow),
        VersionAttrCtor, Blob);
  }

  void emitGuidAttr(TableId ParentTbl, uint32_t ParentRow, const Guid &G) {
    SmallVector<uint8_t, 24> Blob;
    pushU16(Blob, 0x0001);
    pushU32(Blob, G.Data1);
    pushU16(Blob, G.Data2);
    pushU16(Blob, G.Data3);
    Blob.append(G.Data4.begin(), G.Data4.end());
    pushU16(Blob, 0x0000);
    Builder.addCustomAttribute(
        encodeCodedIndex(CodedIndexKind::HasCustomAttribute, ParentTbl,
                         ParentRow),
        GuidAttrCtor, Blob);
  }

  void emitEmptyAttr(TableId ParentTbl, uint32_t ParentRow, uint32_t CtorTok) {
    uint8_t Blob[] = {0x01, 0x00, 0x00, 0x00};
    Builder.addCustomAttribute(
        encodeCodedIndex(CodedIndexKind::HasCustomAttribute, ParentTbl,
                         ParentRow),
        CtorTok, Blob);
  }

  void emitU32Attr(TableId ParentTbl, uint32_t ParentRow, uint32_t CtorTok,
                   uint32_t Val) {
    SmallVector<uint8_t, 8> Blob;
    pushU16(Blob, 0x0001);
    pushU32(Blob, Val);
    pushU16(Blob, 0x0000);
    Builder.addCustomAttribute(
        encodeCodedIndex(CodedIndexKind::HasCustomAttribute, ParentTbl,
                         ParentRow),
        CtorTok, Blob);
  }

  void emitTypeNameAttr(TableId ParentTbl, uint32_t ParentRow, uint32_t CtorTok,
                        StringRef FullTypeName) {
    SmallVector<uint8_t, 64> Blob;
    pushU16(Blob, 0x0001);
    pushSerString(Blob, FullTypeName);
    pushU16(Blob, 0x0000);
    Builder.addCustomAttribute(
        encodeCodedIndex(CodedIndexKind::HasCustomAttribute, ParentTbl,
                         ParentRow),
        CtorTok, Blob);
  }

  void encodeTypeSig(const midl::TypeRef &T, StringRef CurNS,
                     SmallVectorImpl<uint8_t> &Out, bool UnwrapOnePtr = false) {
    int PtrDepth = T.PointerDepth - (UnwrapOnePtr ? 1 : 0);
    if (PtrDepth > 0)
      Out.push_back(ELEMENT_TYPE_BYREF);

    StringRef B = T.BaseName;
    if (B == "void" || B == "HRESULT") {
      Out.push_back(ELEMENT_TYPE_VOID);
      return;
    }
    if (B == "Boolean" || B == "boolean" || B == "bool") {
      Out.push_back(ELEMENT_TYPE_BOOLEAN);
      return;
    }
    if (B == "Char" || B == "Char16" || B == "WCHAR") {
      Out.push_back(ELEMENT_TYPE_CHAR);
      return;
    }
    if (B == "Int8" || B == "small") {
      Out.push_back(ELEMENT_TYPE_I1);
      return;
    }
    if (B == "UInt8" || B == "Byte" || B == "BYTE" || B == "byte") {
      Out.push_back(ELEMENT_TYPE_U1);
      return;
    }
    if (B == "Int16" || B == "INT16" || B == "short") {
      Out.push_back(ELEMENT_TYPE_I2);
      return;
    }
    if (B == "UInt16" || B == "UINT16" || B == "WORD") {
      Out.push_back(ELEMENT_TYPE_U2);
      return;
    }
    if (B == "Int32" || B == "INT32" || B == "int" || B == "long") {
      Out.push_back(ELEMENT_TYPE_I4);
      return;
    }
    if (B == "UInt32" || B == "UINT32" || B == "ULONG" || B == "DWORD") {
      Out.push_back(ELEMENT_TYPE_U4);
      return;
    }
    if (B == "Int64" || B == "INT64" || B == "hyper") {
      Out.push_back(ELEMENT_TYPE_I8);
      return;
    }
    if (B == "UInt64" || B == "UINT64") {
      Out.push_back(ELEMENT_TYPE_U8);
      return;
    }
    if (B == "Single" || B == "FLOAT" || B == "float") {
      Out.push_back(ELEMENT_TYPE_R4);
      return;
    }
    if (B == "Double" || B == "DOUBLE" || B == "double") {
      Out.push_back(ELEMENT_TYPE_R8);
      return;
    }
    if (B == "String" || B == "HSTRING") {
      Out.push_back(ELEMENT_TYPE_STRING);
      return;
    }
    if (B == "Object" || B == "IInspectable") {
      Out.push_back(ELEMENT_TYPE_OBJECT);
      return;
    }
    if (B == "Guid" || B == "GUID") {
      Out.push_back(ELEMENT_TYPE_VALUETYPE);
      encodeCompressedUInt(encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                            TableId::TypeRef, SysGuidTR),
                           Out);
      return;
    }
    if (B == "EventRegistrationToken") {
      Out.push_back(ELEMENT_TYPE_VALUETYPE);
      encodeCompressedUInt(encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                            TableId::TypeRef, EventTokenTR),
                           Out);
      return;
    }

    // Look up local TypeDef (by qualified name or short name).
    std::string Qual =
        (B.contains('.') || CurNS.empty()) ? B.str() : (CurNS + "." + B).str();
    auto It = LocalTypes.find(Qual);
    if (It == LocalTypes.end())
      It = LocalTypes.find(B);
    if (It != LocalTypes.end()) {
      Out.push_back(It->second.IsValueType ? ELEMENT_TYPE_VALUETYPE
                                           : ELEMENT_TYPE_CLASS);
      encodeCompressedUInt(
          encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeDef,
                           It->second.TypeDefIdx),
          Out);
      return;
    }

    // Fallback: external TypeRef under Windows.Foundation.
    StringRef ExtNS = "Windows.Foundation";
    StringRef ExtName = B;
    size_t Dot = B.rfind('.');
    if (Dot != StringRef::npos) {
      ExtNS = B.slice(0, Dot);
      ExtName = B.slice(Dot + 1, B.size());
    }
    uint32_t TR = Builder.addTypeRef(WinFoundScope, ExtNS, ExtName);
    Out.push_back(ELEMENT_TYPE_CLASS);
    encodeCompressedUInt(encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                          TableId::TypeRef, TR),
                         Out);
  }

  /// Build ECMA-335 method signature for a WinRT ABI method (unwrapping
  /// `[out, retval]` into the return type!).
  SmallVector<uint8_t, 32> buildWinRTMethodSig(const MethodDecl &M,
                                               StringRef CurNS,
                                               std::vector<const ParamDecl *> &VisibleParams) {
    const ParamDecl *RetvalParam = nullptr;
    VisibleParams.clear();
    for (const auto &P : M.Params) {
      if (P.Attrs.has("retval")) {
        RetvalParam = &P;
      } else {
        VisibleParams.push_back(&P);
      }
    }

    SmallVector<uint8_t, 32> Sig;
    Sig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS);
    encodeCompressedUInt(static_cast<uint32_t>(VisibleParams.size()), Sig);
    if (RetvalParam) {
      encodeTypeSig(RetvalParam->Type, CurNS, Sig, /*UnwrapOnePtr=*/true);
    } else if (M.ReturnType.BaseName != "HRESULT" &&
               !M.ReturnType.BaseName.empty()) {
      encodeTypeSig(M.ReturnType, CurNS, Sig, /*UnwrapOnePtr=*/false);
    } else {
      Sig.push_back(ELEMENT_TYPE_VOID);
    }
    for (const ParamDecl *P : VisibleParams)
      encodeTypeSig(P->Type, CurNS, Sig, /*UnwrapOnePtr=*/false);
    return Sig;
  }

  void emitEnum(const EnumDecl &ED) {
    uint32_t TD = Builder.addTypeDef(
        tdPublic | tdSealed | tdWindowsRuntime, ED.Namespace,
        ED.effectiveName(),
        encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                         SysEnumTR));

    uint8_t I4Sig[] = {IMAGE_CEE_CS_CALLCONV_FIELD, ELEMENT_TYPE_I4};
    Builder.addField(fdPublic | fdSpecialName | fdRTSpecialName, "value__",
                     I4Sig);

    for (const auto &V : ED.Values) {
      uint32_t F = Builder.addField(
          fdPublic | fdStatic | fdLiteral | fdHasDefault, V.Name, I4Sig);
      uint8_t ValLE[4];
      write32le(ValLE, static_cast<uint32_t>(V.Value));
      Builder.addConstant(
          ELEMENT_TYPE_I4,
          encodeCodedIndex(CodedIndexKind::HasConstant, TableId::Field, F),
          ValLE);
    }

    uint16_t Maj = ED.Attrs.getVersion().first;
    emitVersionAttr(TableId::TypeDef, TD, Maj ? Maj : 1u);
    if (ED.Attrs.has("flags"))
      emitEmptyAttr(TableId::TypeDef, TD, FlagsAttrCtor);
  }

  void emitStruct(const StructDecl &SD) {
    uint32_t TD = Builder.addTypeDef(
        tdPublic | tdSequentialLayout | tdSealed | tdWindowsRuntime,
        SD.Namespace, SD.effectiveName(),
        encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                         SysValueTypeTR));

    for (const auto &F : SD.Fields) {
      SmallVector<uint8_t, 16> Sig;
      Sig.push_back(IMAGE_CEE_CS_CALLCONV_FIELD);
      encodeTypeSig(F.Type, SD.Namespace, Sig);
      Builder.addField(fdPublic, F.Name, Sig);
    }

    uint16_t Maj = SD.Attrs.getVersion().first;
    emitVersionAttr(TableId::TypeDef, TD, Maj ? Maj : 1u);
  }

  void emitInterface(const InterfaceDecl &Itf) {
    bool IsExclusive = Itf.Attrs.has("exclusiveto") ||
                       Itf.Attrs.has("exclusive_to");
    uint32_t Flags = (IsExclusive ? tdNotPublic : tdPublic) | tdInterface |
                     tdAbstract | tdWindowsRuntime;
    uint32_t TD = Builder.addTypeDef(Flags, Itf.Namespace, Itf.Name, 0);

    std::map<std::string, uint32_t> Getters, Setters;
    std::map<std::string, SmallVector<uint8_t, 16>> PropSigs;

    for (const auto &M : Itf.Methods) {
      std::string EffName = M.getEffectiveName();
      bool IsSpecial = M.Attrs.has("propget") || M.Attrs.has("propput") ||
                       StringRef(EffName).starts_with("get_") ||
                       StringRef(EffName).starts_with("put_") ||
                       StringRef(EffName).starts_with("add_") ||
                       StringRef(EffName).starts_with("remove_");
      uint16_t MFlags = mdPublic | mdVirtual | mdNewSlot | mdAbstract |
                        mdHideBySig | (IsSpecial ? mdSpecialName : 0);

      std::vector<const ParamDecl *> VisibleParams;
      auto Sig = buildWinRTMethodSig(M, Itf.Namespace, VisibleParams);
      uint32_t MD = Builder.addMethodDef(0, miIL, MFlags, EffName, Sig);
      InterfaceMethods[{Itf.Name, EffName}] = MD;

      for (size_t I = 0; I < VisibleParams.size(); ++I) {
        const ParamDecl *P = VisibleParams[I];
        uint16_t PFlags = (P->Attrs.has("out") ? pdOut : pdIn);
        Builder.addParam(PFlags, static_cast<uint16_t>(I + 1), P->Name);
      }

      if (M.Attrs.has("propget")) {
        Getters[M.Name] = MD;
        SmallVector<uint8_t, 16> PSig;
        PSig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS |
                       IMAGE_CEE_CS_CALLCONV_PROPERTY);
        PSig.push_back(0); // 0 index params
        for (const auto &P : M.Params) {
          if (P.Attrs.has("retval"))
            encodeTypeSig(P.Type, Itf.Namespace, PSig, /*UnwrapOnePtr=*/true);
        }
        PropSigs[M.Name] = std::move(PSig);
      } else if (M.Attrs.has("propput")) {
        Setters[M.Name] = MD;
      }
    }

    // Emit PropertyMap / Property / MethodSemantics for interface properties.
    if (!PropSigs.empty()) {
      uint32_t FirstProp =
          static_cast<uint32_t>(Builder.getTables().Properties.size() + 1);
      Builder.addPropertyMap(TD, FirstProp);
      for (const auto &KV : PropSigs) {
        uint32_t PropIdx = Builder.addProperty(0, KV.first, KV.second);
        uint32_t Assoc = encodeCodedIndex(CodedIndexKind::HasSemantics,
                                          TableId::Property, PropIdx);
        if (auto It = Getters.find(KV.first); It != Getters.end())
          Builder.addMethodSemantics(msGetter, It->second, Assoc);
        if (auto It = Setters.find(KV.first); It != Setters.end())
          Builder.addMethodSemantics(msSetter, It->second, Assoc);
      }
    }

    if (auto G = Itf.Attrs.getUuid())
      emitGuidAttr(TableId::TypeDef, TD, *G);
    uint16_t Maj = Itf.Attrs.getVersion().first;
    emitVersionAttr(TableId::TypeDef, TD, Maj ? Maj : 1u);
    if (auto Excl = Itf.Attrs.getFirstArg("exclusiveto")) {
      std::string FullExcl = (Excl->find('.') != std::string::npos ||
                              Itf.Namespace.empty())
                                 ? *Excl
                                 : (Itf.Namespace + "." + *Excl);
      emitTypeNameAttr(TableId::TypeDef, TD, ExclusiveToAttrCtor, FullExcl);
    }
  }

  void emitDelegate(const DelegateDecl &Del) {
    uint32_t TD = Builder.addTypeDef(
        tdPublic | tdSealed | tdWindowsRuntime, Del.Namespace, Del.Name,
        encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                         SysDelegateTR));

    // .ctor(Object, IntPtr)
    uint8_t CtorSig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 2, ELEMENT_TYPE_VOID,
                         ELEMENT_TYPE_OBJECT, ELEMENT_TYPE_I};
    Builder.addMethodDef(0, miRuntime,
                         mdPublic | mdHideBySig | mdSpecialName | mdRTSpecialName,
                         ".ctor", CtorSig);
    Builder.addParam(pdIn, 1, "object");
    Builder.addParam(pdIn, 2, "method");

    // Invoke(...)
    MethodDecl InvokeM;
    InvokeM.ReturnType = Del.ReturnType;
    InvokeM.Name = "Invoke";
    InvokeM.Params = Del.Params;
    std::vector<const ParamDecl *> Vis;
    auto InvSig = buildWinRTMethodSig(InvokeM, Del.Namespace, Vis);
    Builder.addMethodDef(0, miRuntime,
                         mdPublic | mdVirtual | mdNewSlot | mdHideBySig,
                         "Invoke", InvSig);
    for (size_t I = 0; I < Vis.size(); ++I)
      Builder.addParam(pdIn, static_cast<uint16_t>(I + 1), Vis[I]->Name);

    if (auto G = Del.Attrs.getUuid())
      emitGuidAttr(TableId::TypeDef, TD, *G);
    emitVersionAttr(TableId::TypeDef, TD, 1);
  }

  void emitRuntimeClass(const RuntimeClassDecl &RC) {
    uint32_t TD = Builder.addTypeDef(
        tdPublic | tdSealed | tdWindowsRuntime, RC.Namespace, RC.Name,
        encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                         SysObjectTR));

    // Emit constructors (.ctor)
    for (const auto &Ctor : RC.Constructors) {
      SmallVector<uint8_t, 32> Sig;
      Sig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS);
      encodeCompressedUInt(static_cast<uint32_t>(Ctor.Params.size()), Sig);
      Sig.push_back(ELEMENT_TYPE_VOID);
      for (const auto &P : Ctor.Params)
        encodeTypeSig(P.Type, RC.Namespace, Sig);
      Builder.addMethodDef(
          0, miRuntime,
          mdPublic | mdHideBySig | mdSpecialName | mdRTSpecialName, ".ctor",
          Sig);
      for (size_t I = 0; I < Ctor.Params.size(); ++I)
        Builder.addParam(pdIn, static_cast<uint16_t>(I + 1),
                         Ctor.Params[I].Name);
    }

    // Emit InterfaceImpls and mirror interface methods onto the runtimeclass
    // with miRuntime + MethodImpl bindings.
    std::map<std::string, uint32_t> Getters, Setters;
    std::map<std::string, SmallVector<uint8_t, 16>> PropSigs;

    for (const auto &Ref : RC.ImplementedInterfaces) {
      std::string FullItf =
          (Ref.InterfaceName.find('.') != std::string::npos ||
           RC.Namespace.empty())
              ? Ref.InterfaceName
              : (RC.Namespace + "." + Ref.InterfaceName);
      uint32_t ItfTDR = 0;
      auto It = LocalTypes.find(FullItf);
      if (It == LocalTypes.end())
        It = LocalTypes.find(Ref.InterfaceName);
      if (It != LocalTypes.end()) {
        ItfTDR = encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                  TableId::TypeDef, It->second.TypeDefIdx);
      } else {
        uint32_t TR =
            Builder.addTypeRef(WinFoundScope, RC.Namespace, Ref.InterfaceName);
        ItfTDR = encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                  TableId::TypeRef, TR);
      }

      uint32_t ImplRow = Builder.addInterfaceImpl(TD, ItfTDR);
      if (Ref.Attrs.has("default"))
        emitEmptyAttr(TableId::InterfaceImpl, ImplRow, DefaultAttrCtor);

      if (const InterfaceDecl *Itf = Unit.findInterface(Ref.InterfaceName)) {
        for (const auto &M : Itf->Methods) {
          std::string EffName = M.getEffectiveName();
          bool IsSpecial = M.Attrs.has("propget") || M.Attrs.has("propput") ||
                           StringRef(EffName).starts_with("get_") ||
                           StringRef(EffName).starts_with("put_");
          uint16_t MFlags = mdPublic | mdVirtual | mdFinal | mdNewSlot |
                            mdHideBySig | (IsSpecial ? mdSpecialName : 0);

          std::vector<const ParamDecl *> VisibleParams;
          auto Sig = buildWinRTMethodSig(M, RC.Namespace, VisibleParams);
          uint32_t ClsMD =
              Builder.addMethodDef(0, miRuntime, MFlags, EffName, Sig);
          for (size_t I = 0; I < VisibleParams.size(); ++I) {
            uint16_t PFlags = (VisibleParams[I]->Attrs.has("out") ? pdOut : pdIn);
            Builder.addParam(PFlags, static_cast<uint16_t>(I + 1),
                             VisibleParams[I]->Name);
          }

          if (auto ItfMDIt = InterfaceMethods.find({Itf->Name, EffName});
              ItfMDIt != InterfaceMethods.end()) {
            Builder.addMethodImpl(
                TD,
                encodeCodedIndex(CodedIndexKind::MethodDefOrRef,
                                 TableId::MethodDef, ClsMD),
                encodeCodedIndex(CodedIndexKind::MethodDefOrRef,
                                 TableId::MethodDef, ItfMDIt->second));
          }

          if (M.Attrs.has("propget")) {
            Getters[M.Name] = ClsMD;
            SmallVector<uint8_t, 16> PSig;
            PSig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS |
                           IMAGE_CEE_CS_CALLCONV_PROPERTY);
            PSig.push_back(0);
            for (const auto &P : M.Params)
              if (P.Attrs.has("retval"))
                encodeTypeSig(P.Type, RC.Namespace, PSig, true);
            PropSigs[M.Name] = std::move(PSig);
          } else if (M.Attrs.has("propput")) {
            Setters[M.Name] = ClsMD;
          }
        }
      }
    }

    if (!PropSigs.empty()) {
      uint32_t FirstProp =
          static_cast<uint32_t>(Builder.getTables().Properties.size() + 1);
      Builder.addPropertyMap(TD, FirstProp);
      for (const auto &KV : PropSigs) {
        uint32_t PropIdx = Builder.addProperty(0, KV.first, KV.second);
        uint32_t Assoc = encodeCodedIndex(CodedIndexKind::HasSemantics,
                                          TableId::Property, PropIdx);
        if (auto It = Getters.find(KV.first); It != Getters.end())
          Builder.addMethodSemantics(msGetter, It->second, Assoc);
        if (auto It = Setters.find(KV.first); It != Setters.end())
          Builder.addMethodSemantics(msSetter, It->second, Assoc);
      }
    }

    // Standard WinRT runtimeclass CustomAttributes.
    uint16_t Maj = RC.Attrs.getVersion().first;
    emitVersionAttr(TableId::TypeDef, TD, Maj ? Maj : 1u);

    if (RC.Attrs.has("activatable"))
      emitU32Attr(TableId::TypeDef, TD, ActivatableVerAttrCtor,
                  Maj ? Maj : 1u);

    if (auto MB = RC.Attrs.getFirstArg("marshaling_behavior")) {
      uint32_t Val = 2; // Agile = 2, None = 1, Standard = 2/3
      if (StringRef(*MB).equals_insensitive("none"))
        Val = 1;
      else if (StringRef(*MB).equals_insensitive("agile"))
        Val = 2;
      else if (StringRef(*MB).equals_insensitive("standard"))
        Val = 3;
      emitU32Attr(TableId::TypeDef, TD, MarshalingAttrCtor, Val);
    }

    if (auto TH = RC.Attrs.getFirstArg("threading")) {
      uint32_t Val = 3; // STA = 1, MTA = 2, Both = 3
      if (StringRef(*TH).equals_insensitive("sta"))
        Val = 1;
      else if (StringRef(*TH).equals_insensitive("mta"))
        Val = 2;
      else if (StringRef(*TH).equals_insensitive("both"))
        Val = 3;
      emitU32Attr(TableId::TypeDef, TD, ThreadingAttrCtor, Val);
    }
  }
};

} // namespace

Expected<std::vector<uint8_t>> llvm::midl::emitWinMD(const MIDLUnit &Unit,
                                                     const MidlOptions &Opts,
                                                     StringRef AssemblyName) {
  (void)Opts;
  WinMDEmitter Emitter(Unit, AssemblyName);
  return Emitter.emit();
}
