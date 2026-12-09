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

    initMetadataAttributes();

    // Row 1: <Module>
    Builder.addTypeDef(0, "", "<Module>", 0);

    // Track imported value types so external TypeRefs know ELEMENT_TYPE_VALUETYPE
    // vs ELEMENT_TYPE_CLASS!
    auto recordImportedType = [&](StringRef NS, StringRef Name, bool IsVal) {
      std::string Full = NS.empty() ? Name.str() : (NS + "." + Name).str();
      ImportedTypes[Full] = {NS.str(), Name.str(), IsVal};
      if (!ImportedTypes.count(Name))
        ImportedTypes[Name] = {NS.str(), Name.str(), IsVal};
    };
    for (const auto &E : Unit.Enums)
      if (E.IsImported)
        recordImportedType(E.Namespace, E.effectiveName(), true);
    for (const auto &S : Unit.Structs)
      if (S.IsImported)
        recordImportedType(S.Namespace, S.effectiveName(), true);
    for (const auto &I : Unit.Interfaces)
      if (I.IsImported && !I.IsForwardDecl)
        recordImportedType(I.Namespace, I.Name, false);
    for (const auto &D : Unit.Delegates)
      if (D.IsImported)
        recordImportedType(D.Namespace, D.Name, false);
    for (const auto &RC : Unit.RuntimeClasses)
      if (RC.IsImported && !RC.IsForwardDecl)
        recordImportedType(RC.Namespace, RC.Name, false);

    // Pre-register local (non-imported) TypeDef row indices in exact emission
    // order so forward references inside signatures & InterfaceImpl work.
    uint32_t NextTD = 2;
    auto registerType = [&](StringRef NS, StringRef Name, bool IsVal) {
      std::string Full = NS.empty() ? Name.str() : (NS + "." + Name).str();
      uint32_t Idx = NextTD++;
      LocalTypes[Full] = {Idx, IsVal};
      if (!LocalTypes.count(Name))
        LocalTypes[Name] = {Idx, IsVal};
    };

    for (const auto &AC : Unit.ApiContracts)
      if (!AC.IsImported)
        registerType(AC.Namespace, AC.Name, true);
    for (const auto &E : Unit.Enums)
      if (!E.IsImported)
        registerType(E.Namespace, E.effectiveName(), true);
    for (const auto &S : Unit.Structs)
      if (!S.IsImported)
        registerType(S.Namespace, S.effectiveName(), true);
    for (const auto &I : Unit.Interfaces)
      if (!I.IsImported && !I.IsForwardDecl)
        registerType(I.Namespace, I.Name, false);
    for (const auto &D : Unit.Delegates)
      if (!D.IsImported)
        registerType(D.Namespace, D.Name, false);
    for (const auto &RC : Unit.RuntimeClasses)
      if (!RC.IsImported && !RC.IsForwardDecl)
        registerType(RC.Namespace, RC.Name, false);

    // Emit TypeDefs in matching order!
    for (const auto &AC : Unit.ApiContracts)
      if (!AC.IsImported)
        emitApiContract(AC);
    for (const auto &E : Unit.Enums)
      if (!E.IsImported)
        emitEnum(E);
    for (const auto &S : Unit.Structs)
      if (!S.IsImported)
        emitStruct(S);
    for (const auto &I : Unit.Interfaces)
      if (!I.IsImported && !I.IsForwardDecl)
        emitInterface(I);
    for (const auto &D : Unit.Delegates)
      if (!D.IsImported)
        emitDelegate(D);
    for (const auto &RC : Unit.RuntimeClasses)
      if (!RC.IsImported && !RC.IsForwardDecl)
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
  StringMap<uint32_t> ExternalScopes;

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
  uint32_t ActivatableFactoryAttrCtor = 0;
  uint32_t StaticAttrCtor = 0;
  uint32_t OverloadAttrCtor = 0;
  uint32_t DefaultOverloadAttrCtor = 0;
  uint32_t ApiContractAttrCtor = 0;
  uint32_t ContractVerAttrCtor = 0;
  uint32_t InternalAttrCtor = 0;
  uint32_t ThreadingAttrCtor = 0;
  uint32_t MarshalingAttrCtor = 0;
  uint32_t FlagsAttrCtor = 0;

  struct ImportedTypeInfo {
    std::string Namespace;
    std::string Name;
    bool IsValueType = false;
  };
  StringMap<TypeInfoEntry> LocalTypes;
  StringMap<ImportedTypeInfo> ImportedTypes;
  // Map (InterfaceName, EffectiveMethodName) -> MethodDef 1-based row index
  std::map<std::pair<std::string, std::string>, uint32_t> InterfaceMethods;

  uint32_t getExternalScope(StringRef Namespace) {
    if (Namespace.empty() || Namespace == "Windows.Foundation" ||
        Namespace.starts_with("Windows.Foundation."))
      return WinFoundScope;
    auto It = ExternalScopes.find(Namespace);
    if (It != ExternalScopes.end())
      return It->second;
    uint32_t AR = Builder.addAssemblyRef(Namespace, 255, 255, 255, 255,
                                         afContentType_WindowsRuntime);
    uint32_t Scope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                      TableId::AssemblyRef, AR);
    ExternalScopes[Namespace] = Scope;
    return Scope;
  }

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
    // ActivatableAttribute(System.Type, uint32)
    {
      SmallVector<uint8_t, 16> Sig;
      Sig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS);
      Sig.push_back(2);
      Sig.push_back(ELEMENT_TYPE_VOID);
      Sig.push_back(ELEMENT_TYPE_CLASS);
      encodeCompressedUInt(encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                            TableId::TypeRef, SysTypeTR),
                           Sig);
      Sig.push_back(ELEMENT_TYPE_U4);
      ActivatableFactoryAttrCtor = addAttrCtor("ActivatableAttribute", Sig);
    }
    // StaticAttribute(System.Type, uint32)
    {
      SmallVector<uint8_t, 16> Sig;
      Sig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS);
      Sig.push_back(2);
      Sig.push_back(ELEMENT_TYPE_VOID);
      Sig.push_back(ELEMENT_TYPE_CLASS);
      encodeCompressedUInt(encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                            TableId::TypeRef, SysTypeTR),
                           Sig);
      Sig.push_back(ELEMENT_TYPE_U4);
      StaticAttrCtor = addAttrCtor("StaticAttribute", Sig);
    }
    // OverloadAttribute(string)
    {
      uint8_t Sig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 1, ELEMENT_TYPE_VOID,
                       ELEMENT_TYPE_STRING};
      OverloadAttrCtor = addAttrCtor("OverloadAttribute", Sig);
    }
    // DefaultOverloadAttribute()
    {
      uint8_t Sig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 0, ELEMENT_TYPE_VOID};
      DefaultOverloadAttrCtor = addAttrCtor("DefaultOverloadAttribute", Sig);
    }
    // ApiContractAttribute()
    {
      uint8_t Sig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 0, ELEMENT_TYPE_VOID};
      ApiContractAttrCtor = addAttrCtor("ApiContractAttribute", Sig);
    }
    // ContractVersionAttribute(uint32)
    {
      uint8_t Sig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 1, ELEMENT_TYPE_VOID,
                       ELEMENT_TYPE_U4};
      ContractVerAttrCtor = addAttrCtor("ContractVersionAttribute", Sig);
    }
    // InternalAttribute()
    {
      uint8_t Sig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 0, ELEMENT_TYPE_VOID};
      InternalAttrCtor = addAttrCtor("InternalAttribute", Sig);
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
          encodeCodedIndex(CodedIndexKind::MemberRefParent, TableId::TypeRef,
                           FA),
          ".ctor", Sig);
      FlagsAttrCtor = encodeCodedIndex(CodedIndexKind::CustomAttributeType,
                                       TableId::MemberRef, MR);
    }
  }

  void emitVersionAttr(TableId ParentTbl, uint32_t ParentRow, uint32_t Ver) {
    SmallVector<uint8_t, 8> Blob;
    pushU16(Blob, 0x0001);
    pushU32(Blob, Ver);
    pushU16(Blob, 0x0000);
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

  void emitStringAttr(TableId ParentTbl, uint32_t ParentRow, uint32_t CtorTok,
                      StringRef Str) {
    SmallVector<uint8_t, 64> Blob;
    pushU16(Blob, 0x0001);
    pushSerString(Blob, Str);
    pushU16(Blob, 0x0000);
    Builder.addCustomAttribute(
        encodeCodedIndex(CodedIndexKind::HasCustomAttribute, ParentTbl,
                         ParentRow),
        CtorTok, Blob);
  }

  void emitTypeAndU32Attr(TableId ParentTbl, uint32_t ParentRow,
                          uint32_t CtorTok, StringRef FullTypeName,
                          uint32_t Ver) {
    SmallVector<uint8_t, 64> Blob;
    pushU16(Blob, 0x0001);
    pushSerString(Blob, FullTypeName);
    pushU32(Blob, Ver);
    pushU16(Blob, 0x0000);
    Builder.addCustomAttribute(
        encodeCodedIndex(CodedIndexKind::HasCustomAttribute, ParentTbl,
                         ParentRow),
        CtorTok, Blob);
  }

  uint32_t resolveTypeDefOrRef(StringRef RawName, StringRef CurNS,
                               bool *OutIsValueType = nullptr) {
    std::string Qual = (RawName.contains('.') || CurNS.empty())
                           ? RawName.str()
                           : (CurNS + "." + RawName).str();
    auto It = LocalTypes.find(Qual);
    if (It == LocalTypes.end())
      It = LocalTypes.find(RawName);
    if (It != LocalTypes.end()) {
      if (OutIsValueType)
        *OutIsValueType = It->second.IsValueType;
      return encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeDef,
                              It->second.TypeDefIdx);
    }

    // Check imported IDL types so external TypeRefs use their true namespace
    // and value-type classification.
    auto ImpIt = ImportedTypes.find(Qual);
    if (ImpIt == ImportedTypes.end())
      ImpIt = ImportedTypes.find(RawName);
    if (ImpIt != ImportedTypes.end()) {
      if (OutIsValueType)
        *OutIsValueType = ImpIt->second.IsValueType;
      uint32_t Scope = getExternalScope(ImpIt->second.Namespace);
      uint32_t TR = Builder.addTypeRef(Scope, ImpIt->second.Namespace,
                                       ImpIt->second.Name);
      return encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                              TR);
    }

    if (OutIsValueType)
      *OutIsValueType = false;

    StringRef ExtNS = "Windows.Foundation";
    StringRef ExtName = RawName;
    size_t Dot = RawName.rfind('.');
    if (Dot != StringRef::npos) {
      ExtNS = RawName.slice(0, Dot);
      ExtName = RawName.slice(Dot + 1, RawName.size());
    }
    uint32_t Scope = getExternalScope(ExtNS);
    uint32_t TR = Builder.addTypeRef(Scope, ExtNS, ExtName);
    return encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef, TR);
  }

  static midl::TypeRef parseTypeRefFromString(StringRef S) {
    S = S.trim();
    midl::TypeRef TR;
    // WinRT MIDL 2.0 generic interface arguments write reference types with a
    // trailing '*' (e.g. `IInspectable*`, `IKeyValuePair<HSTRING, HSTRING>*`),
    // which are encoded as ELEMENT_TYPE_OBJECT / ELEMENT_TYPE_CLASS in WinMD
    // TypeSpec signatures rather than ELEMENT_TYPE_BYREF.
    while (S.ends_with("*"))
      S = S.drop_back().rtrim();
    size_t Lt = S.find('<');
    if (Lt == StringRef::npos) {
      TR.BaseName = S.str();
      return TR;
    }
    TR.BaseName = S.slice(0, Lt).rtrim().str();
    size_t Gt = S.rfind('>');
    if (Gt == StringRef::npos || Gt <= Lt)
      return TR;
    StringRef ArgsStr = S.slice(Lt + 1, Gt);
    int Depth = 0;
    size_t Start = 0;
    for (size_t I = 0; I <= ArgsStr.size(); ++I) {
      if (I < ArgsStr.size()) {
        if (ArgsStr[I] == '<')
          ++Depth;
        else if (ArgsStr[I] == '>')
          --Depth;
      }
      if (I == ArgsStr.size() || (ArgsStr[I] == ',' && Depth == 0)) {
        StringRef Arg = ArgsStr.slice(Start, I).trim();
        if (!Arg.empty())
          TR.GenericArgs.push_back(parseTypeRefFromString(Arg));
        Start = I + 1;
      }
    }
    return TR;
  }

  uint32_t encodeTypeAsTypeDefOrRef(const midl::TypeRef &T, StringRef CurNS) {
    if (!T.GenericArgs.empty()) {
      SmallVector<uint8_t, 32> Sig;
      encodeTypeSig(T, CurNS, Sig, /*UnwrapOnePtr=*/false);
      uint32_t TS = Builder.addTypeSpec(Sig);
      return encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeSpec,
                              TS);
    }
    StringRef B =
        T.WinMDOverrideBase.empty() ? StringRef(T.BaseName)
                                    : StringRef(T.WinMDOverrideBase);
    return resolveTypeDefOrRef(B, CurNS);
  }

  void encodeTypeSig(const midl::TypeRef &T, StringRef CurNS,
                     SmallVectorImpl<uint8_t> &Out, bool UnwrapOnePtr = false) {
    int PtrDepth = T.PointerDepth - (UnwrapOnePtr ? 1 : 0);
    if (PtrDepth > 0)
      Out.push_back(ELEMENT_TYPE_BYREF);

    if (T.IsArray)
      Out.push_back(ELEMENT_TYPE_SZARRAY);

    StringRef B =
        T.WinMDOverrideBase.empty() ? StringRef(T.BaseName)
                                    : StringRef(T.WinMDOverrideBase);

    // Parameterized generic instantiation:
    // ELEMENT_TYPE_GENERICINST, ELEMENT_TYPE_CLASS, <TypeDefOrRef `N>, N, <args...>
    if (!T.GenericArgs.empty()) {
      std::string GenName = B.str() + "`" + std::to_string(T.GenericArgs.size());
      bool IsVal = false;
      uint32_t GenTDR = resolveTypeDefOrRef(GenName, CurNS, &IsVal);
      Out.push_back(ELEMENT_TYPE_GENERICINST);
      Out.push_back(IsVal ? ELEMENT_TYPE_VALUETYPE : ELEMENT_TYPE_CLASS);
      encodeCompressedUInt(GenTDR, Out);
      encodeCompressedUInt(static_cast<uint32_t>(T.GenericArgs.size()), Out);
      for (const auto &Arg : T.GenericArgs)
        encodeTypeSig(Arg, CurNS, Out, /*UnwrapOnePtr=*/false);
      return;
    }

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

    bool IsVal = false;
    uint32_t TDR = resolveTypeDefOrRef(B, CurNS, &IsVal);
    Out.push_back(IsVal ? ELEMENT_TYPE_VALUETYPE : ELEMENT_TYPE_CLASS);
    encodeCompressedUInt(TDR, Out);
  }

  /// Build ECMA-335 method signature for a WinRT ABI method (unwrapping
  /// `[out, retval]` into the return type).
  SmallVector<uint8_t, 32>
  buildWinRTMethodSig(const MethodDecl &M, StringRef CurNS,
                      std::vector<const ParamDecl *> &VisibleParams,
                      bool IsStatic = false,
                      const ParamDecl **OutRetvalParam = nullptr) {
    const ParamDecl *RetvalParam = nullptr;
    VisibleParams.clear();
    for (const auto &P : M.Params) {
      if (P.Attrs.has("retval")) {
        RetvalParam = &P;
      } else {
        VisibleParams.push_back(&P);
      }
    }
    if (OutRetvalParam)
      *OutRetvalParam = RetvalParam;

    SmallVector<uint8_t, 32> Sig;
    Sig.push_back(IsStatic ? IMAGE_CEE_CS_CALLCONV_DEFAULT
                           : IMAGE_CEE_CS_CALLCONV_HASTHIS);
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

  /// Emit Param rows for a WinRT method: optional Sequence 0 return-value
  /// entry (preserving the IDL `[retval]` parameter name, matching midl.exe),
  /// followed by Sequence 1..N for visible parameters.
  void emitMethodParams(const MethodDecl &M, const ParamDecl *RetvalParam,
                        ArrayRef<const ParamDecl *> VisibleParams) {
    if (RetvalParam) {
      StringRef RetName = RetvalParam->Name.empty()
                              ? StringRef("value")
                              : StringRef(RetvalParam->Name);
      Builder.addParam(/*Flags=*/0, /*Sequence=*/0, RetName);
    } else if (!M.ReturnType.BaseName.empty() &&
               M.ReturnType.BaseName != "void" &&
               M.ReturnType.BaseName != "HRESULT") {
      Builder.addParam(/*Flags=*/0, /*Sequence=*/0, "result");
    }

    for (size_t I = 0; I < VisibleParams.size(); ++I) {
      const ParamDecl *P = VisibleParams[I];
      uint16_t PFlags = (P->Attrs.has("out") ? pdOut : pdIn);
      Builder.addParam(PFlags, static_cast<uint16_t>(I + 1), P->Name);
    }
  }

  static std::string winMDMethodName(const MethodDecl &M) {
    if (M.Attrs.has("propget"))
      return "get_" + M.Name;
    if (M.Attrs.has("propput"))
      return "put_" + M.Name;
    if (M.Attrs.has("propputref"))
      return "putref_" + M.Name;
    return M.Name;
  }

  void emitMethodOverloadAttrs(uint32_t MD, const MethodDecl &M) {
    if (auto MN = M.Attrs.getFirstArg("method_name"))
      emitStringAttr(TableId::MethodDef, MD, OverloadAttrCtor, *MN);
    if (M.Attrs.has("default_overload"))
      emitEmptyAttr(TableId::MethodDef, MD, DefaultOverloadAttrCtor);
  }

  void emitApiContract(const ApiContractDecl &AC) {
    uint32_t TD = Builder.addTypeDef(
        tdPublic | tdSequentialLayout | tdSealed | tdWindowsRuntime,
        AC.Namespace, AC.Name,
        encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                         SysValueTypeTR));
    emitEmptyAttr(TableId::TypeDef, TD, ApiContractAttrCtor);
    uint32_t Ver = 0x00010000u;
    if (auto CV = AC.Attrs.getFirstArg("contractversion")) {
      auto [Maj, Min] = StringRef(*CV).split('.');
      uint64_t MajN = 1, MinN = 0;
      Maj.trim().getAsInteger(0, MajN);
      if (!Min.empty())
        Min.trim().getAsInteger(0, MinN);
      Ver = static_cast<uint32_t>((MajN << 16) | (MinN & 0xFFFFu));
    }
    emitU32Attr(TableId::TypeDef, TD, ContractVerAttrCtor, Ver);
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
    if (ED.Attrs.has("internal"))
      emitEmptyAttr(TableId::TypeDef, TD, InternalAttrCtor);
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
    if (SD.Attrs.has("internal"))
      emitEmptyAttr(TableId::TypeDef, TD, InternalAttrCtor);
  }

  void emitEventsAndProperties(
      uint32_t TD, const std::map<std::string, uint32_t> &Getters,
      const std::map<std::string, uint32_t> &Setters,
      const std::map<std::string, SmallVector<uint8_t, 16>> &PropSigs,
      const std::map<std::string, uint32_t> &EventAdders,
      const std::map<std::string, uint32_t> &EventRemovers,
      const std::map<std::string, uint32_t> &EventTypes) {
    if (!EventTypes.empty()) {
      uint32_t FirstEv =
          static_cast<uint32_t>(Builder.getTables().Events.size() + 1);
      Builder.addEventMap(TD, FirstEv);
      for (const auto &KV : EventTypes) {
        uint32_t EvIdx = Builder.addEvent(0, KV.first, KV.second);
        uint32_t Assoc =
            encodeCodedIndex(CodedIndexKind::HasSemantics, TableId::Event, EvIdx);
        if (auto It = EventAdders.find(KV.first); It != EventAdders.end())
          Builder.addMethodSemantics(msAddOn, It->second, Assoc);
        if (auto It = EventRemovers.find(KV.first); It != EventRemovers.end())
          Builder.addMethodSemantics(msRemoveOn, It->second, Assoc);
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
  }

  void emitInterface(const InterfaceDecl &Itf) {
    bool IsExclusive =
        Itf.Attrs.has("exclusiveto") || Itf.Attrs.has("exclusive_to");
    uint32_t Flags = (IsExclusive ? tdNotPublic : tdPublic) | tdInterface |
                     tdAbstract | tdWindowsRuntime;
    uint32_t TD = Builder.addTypeDef(Flags, Itf.Namespace, Itf.Name, 0);

    // Emit InterfaceImpl rows for `requires` interfaces.
    for (const auto &Req : Itf.RequiredInterfaces) {
      uint32_t ReqTDR = encodeTypeAsTypeDefOrRef(Req, Itf.Namespace);
      Builder.addInterfaceImpl(TD, ReqTDR);
    }

    std::map<std::string, uint32_t> Getters, Setters;
    std::map<std::string, SmallVector<uint8_t, 16>> PropSigs;
    std::map<std::string, uint32_t> EventAdders, EventRemovers, EventTypes;

    for (const auto &M : Itf.Methods) {
      std::string MDName = winMDMethodName(M);
      std::string EffKey = M.getEffectiveName();
      bool IsEventAdd = M.Attrs.has("eventadd") ||
                        StringRef(MDName).starts_with("add_");
      bool IsEventRem = M.Attrs.has("eventremove") ||
                        StringRef(MDName).starts_with("remove_");
      bool IsSpecial = M.Attrs.has("propget") || M.Attrs.has("propput") ||
                       StringRef(MDName).starts_with("get_") ||
                       StringRef(MDName).starts_with("put_") || IsEventAdd ||
                       IsEventRem;
      uint16_t MFlags = mdPublic | mdVirtual | mdNewSlot | mdAbstract |
                        mdHideBySig | (IsSpecial ? mdSpecialName : 0);

      std::vector<const ParamDecl *> VisibleParams;
      const ParamDecl *RetvalParam = nullptr;
      auto Sig = buildWinRTMethodSig(M, Itf.Namespace, VisibleParams,
                                     /*IsStatic=*/false, &RetvalParam);
      uint32_t MD = Builder.addMethodDef(0, miIL, MFlags, MDName, Sig);
      InterfaceMethods[{Itf.Name, EffKey}] = MD;
      emitMethodOverloadAttrs(MD, M);

      emitMethodParams(M, RetvalParam, VisibleParams);

      if (M.Attrs.has("propget")) {
        Getters[M.Name] = MD;
        SmallVector<uint8_t, 16> PSig;
        PSig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS |
                       IMAGE_CEE_CS_CALLCONV_PROPERTY);
        PSig.push_back(0);
        for (const auto &P : M.Params)
          if (P.Attrs.has("retval"))
            encodeTypeSig(P.Type, Itf.Namespace, PSig, /*UnwrapOnePtr=*/true);
        PropSigs[M.Name] = std::move(PSig);
      } else if (M.Attrs.has("propput")) {
        Setters[M.Name] = MD;
      } else if (IsEventAdd && StringRef(MDName).starts_with("add_")) {
        std::string EvName = MDName.substr(4);
        EventAdders[EvName] = MD;
        if (!VisibleParams.empty())
          EventTypes[EvName] =
              encodeTypeAsTypeDefOrRef(VisibleParams[0]->Type, Itf.Namespace);
      } else if (IsEventRem && StringRef(MDName).starts_with("remove_")) {
        std::string EvName = MDName.substr(7);
        EventRemovers[EvName] = MD;
      }
    }

    emitEventsAndProperties(TD, Getters, Setters, PropSigs, EventAdders,
                            EventRemovers, EventTypes);

    if (auto G = Itf.Attrs.getUuid())
      emitGuidAttr(TableId::TypeDef, TD, *G);
    uint16_t Maj = Itf.Attrs.getVersion().first;
    emitVersionAttr(TableId::TypeDef, TD, Maj ? Maj : 1u);
    if (auto Excl = Itf.Attrs.getFirstArg("exclusiveto")) {
      std::string FullExcl = (Excl->find('.') != std::string::npos ||
                              Itf.Namespace.empty())
                                 ? *Excl
                                 : (Itf.Namespace + "." + *Excl);
      emitStringAttr(TableId::TypeDef, TD, ExclusiveToAttrCtor, FullExcl);
    }
    if (Itf.Attrs.has("internal"))
      emitEmptyAttr(TableId::TypeDef, TD, InternalAttrCtor);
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
    const ParamDecl *RetvalParam = nullptr;
    auto InvSig = buildWinRTMethodSig(InvokeM, Del.Namespace, Vis,
                                      /*IsStatic=*/false, &RetvalParam);
    Builder.addMethodDef(0, miRuntime,
                         mdPublic | mdVirtual | mdNewSlot | mdHideBySig,
                         "Invoke", InvSig);
    emitMethodParams(InvokeM, RetvalParam, Vis);

    if (auto G = Del.Attrs.getUuid())
      emitGuidAttr(TableId::TypeDef, TD, *G);
    emitVersionAttr(TableId::TypeDef, TD, 1);
    if (Del.Attrs.has("internal"))
      emitEmptyAttr(TableId::TypeDef, TD, InternalAttrCtor);
  }

  void emitRuntimeClass(const RuntimeClassDecl &RC) {
    uint32_t ExtendsTDR = encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                           TableId::TypeRef, SysObjectTR);
    if (!RC.BaseName.empty())
      ExtendsTDR = resolveTypeDefOrRef(RC.BaseName, RC.Namespace);

    uint32_t Flags = tdPublic | tdWindowsRuntime |
                     (RC.Attrs.has("unsealed") ? 0u : tdSealed);
    uint32_t TD =
        Builder.addTypeDef(Flags, RC.Namespace, RC.Name, ExtendsTDR);

    // Emit constructors (.ctor)
    for (const auto &Ctor : RC.Constructors) {
      SmallVector<uint8_t, 32> Sig;
      Sig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS);
      encodeCompressedUInt(static_cast<uint32_t>(Ctor.Params.size()), Sig);
      Sig.push_back(ELEMENT_TYPE_VOID);
      for (const auto &P : Ctor.Params)
        encodeTypeSig(P.Type, RC.Namespace, Sig);
      uint32_t CtorMD = Builder.addMethodDef(
          0, miRuntime,
          mdPublic | mdHideBySig | mdSpecialName | mdRTSpecialName, ".ctor",
          Sig);
      emitMethodOverloadAttrs(CtorMD, Ctor);
      for (size_t I = 0; I < Ctor.Params.size(); ++I)
        Builder.addParam(pdIn, static_cast<uint16_t>(I + 1),
                         Ctor.Params[I].Name);
    }

    // Emit InterfaceImpls and mirror interface methods onto the runtimeclass
    // with miRuntime + MethodImpl bindings.
    std::map<std::string, uint32_t> Getters, Setters;
    std::map<std::string, SmallVector<uint8_t, 16>> PropSigs;
    std::map<std::string, uint32_t> EventAdders, EventRemovers, EventTypes;

    for (const auto &Ref : RC.ImplementedInterfaces) {
      uint32_t ItfTDR =
          StringRef(Ref.InterfaceName).contains('<')
              ? encodeTypeAsTypeDefOrRef(
                    parseTypeRefFromString(Ref.InterfaceName), RC.Namespace)
              : resolveTypeDefOrRef(Ref.InterfaceName, RC.Namespace);
      uint32_t ImplRow = Builder.addInterfaceImpl(TD, ItfTDR);
      if (Ref.Attrs.has("default"))
        emitEmptyAttr(TableId::InterfaceImpl, ImplRow, DefaultAttrCtor);

      if (const InterfaceDecl *Itf = Unit.findInterface(Ref.InterfaceName)) {
        for (const auto &M : Itf->Methods) {
          std::string MDName = winMDMethodName(M);
          std::string EffKey = M.getEffectiveName();
          bool IsEventAdd = M.Attrs.has("eventadd") ||
                            StringRef(MDName).starts_with("add_");
          bool IsEventRem = M.Attrs.has("eventremove") ||
                            StringRef(MDName).starts_with("remove_");
          bool IsSpecial = M.Attrs.has("propget") || M.Attrs.has("propput") ||
                           StringRef(MDName).starts_with("get_") ||
                           StringRef(MDName).starts_with("put_") ||
                           IsEventAdd || IsEventRem;
          uint16_t MFlags = mdPublic | mdVirtual | mdFinal | mdNewSlot |
                            mdHideBySig | (IsSpecial ? mdSpecialName : 0);

          std::vector<const ParamDecl *> VisibleParams;
          const ParamDecl *RetvalParam = nullptr;
          auto Sig = buildWinRTMethodSig(M, RC.Namespace, VisibleParams,
                                         /*IsStatic=*/false, &RetvalParam);
          uint32_t ClsMD =
              Builder.addMethodDef(0, miRuntime, MFlags, MDName, Sig);
          emitMethodOverloadAttrs(ClsMD, M);
          emitMethodParams(M, RetvalParam, VisibleParams);

          if (auto ItfMDIt = InterfaceMethods.find({Itf->Name, EffKey});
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
          } else if (IsEventAdd && StringRef(MDName).starts_with("add_")) {
            std::string EvName = MDName.substr(4);
            EventAdders[EvName] = ClsMD;
            if (!VisibleParams.empty())
              EventTypes[EvName] =
                  encodeTypeAsTypeDefOrRef(VisibleParams[0]->Type, RC.Namespace);
          } else if (IsEventRem && StringRef(MDName).starts_with("remove_")) {
            std::string EvName = MDName.substr(7);
            EventRemovers[EvName] = ClsMD;
          }
        }
      }
    }

    // Mirror static methods from synthesized I<Class>Statics onto the class.
    for (const auto &A : RC.Attrs.Items) {
      if (!StringRef(A.Name).equals_insensitive("static") || A.Args.empty())
        continue;
      StringRef Short = A.Args[0];
      size_t Dot = Short.rfind('.');
      if (Dot != StringRef::npos)
        Short = Short.slice(Dot + 1, Short.size());
      if (const InterfaceDecl *StatItf = Unit.findInterface(Short)) {
        for (const auto &M : StatItf->Methods) {
          std::string MDName = winMDMethodName(M);
          bool IsSpecial = M.Attrs.has("propget") || M.Attrs.has("propput") ||
                           StringRef(MDName).starts_with("get_") ||
                           StringRef(MDName).starts_with("put_") ||
                           StringRef(MDName).starts_with("add_") ||
                           StringRef(MDName).starts_with("remove_");
          uint16_t MFlags =
              mdPublic | mdStatic | mdHideBySig | (IsSpecial ? mdSpecialName : 0);
          std::vector<const ParamDecl *> VisibleParams;
          const ParamDecl *RetvalParam = nullptr;
          auto Sig = buildWinRTMethodSig(M, RC.Namespace, VisibleParams,
                                         /*IsStatic=*/true, &RetvalParam);
          uint32_t ClsMD =
              Builder.addMethodDef(0, miRuntime, MFlags, MDName, Sig);
          emitMethodOverloadAttrs(ClsMD, M);
          emitMethodParams(M, RetvalParam, VisibleParams);
          if (M.Attrs.has("propget")) {
            Getters[M.Name] = ClsMD;
            SmallVector<uint8_t, 16> PSig;
            PSig.push_back(IMAGE_CEE_CS_CALLCONV_PROPERTY);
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

    emitEventsAndProperties(TD, Getters, Setters, PropSigs, EventAdders,
                            EventRemovers, EventTypes);

    // Standard WinRT runtimeclass CustomAttributes.
    uint16_t Maj = RC.Attrs.getVersion().first;
    uint32_t Ver = Maj ? Maj : 1u;
    emitVersionAttr(TableId::TypeDef, TD, Ver);

    if (RC.Attrs.has("activatable"))
      emitU32Attr(TableId::TypeDef, TD, ActivatableVerAttrCtor, Ver);

    for (const auto &A : RC.Attrs.Items) {
      if (StringRef(A.Name).equals_insensitive("activatable_factory") &&
          !A.Args.empty()) {
        emitTypeAndU32Attr(TableId::TypeDef, TD, ActivatableFactoryAttrCtor,
                           A.Args[0], Ver);
      } else if (StringRef(A.Name).equals_insensitive("static") &&
                 !A.Args.empty()) {
        emitTypeAndU32Attr(TableId::TypeDef, TD, StaticAttrCtor, A.Args[0], Ver);
      }
    }

    if (auto MB = RC.Attrs.getFirstArg("marshaling_behavior")) {
      uint32_t Val = 2;
      if (StringRef(*MB).equals_insensitive("none"))
        Val = 1;
      else if (StringRef(*MB).equals_insensitive("agile"))
        Val = 2;
      else if (StringRef(*MB).equals_insensitive("standard"))
        Val = 3;
      emitU32Attr(TableId::TypeDef, TD, MarshalingAttrCtor, Val);
    }

    if (auto TH = RC.Attrs.getFirstArg("threading")) {
      uint32_t Val = 3;
      if (StringRef(*TH).equals_insensitive("sta"))
        Val = 1;
      else if (StringRef(*TH).equals_insensitive("mta"))
        Val = 2;
      else if (StringRef(*TH).equals_insensitive("both"))
        Val = 3;
      emitU32Attr(TableId::TypeDef, TD, ThreadingAttrCtor, Val);
    }

    if (RC.Attrs.has("internal"))
      emitEmptyAttr(TableId::TypeDef, TD, InternalAttrCtor);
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
