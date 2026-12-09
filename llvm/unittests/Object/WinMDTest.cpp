//===- WinMDTest.cpp - Tests for llvm::object::winmd ----------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Object/WinMD.h"
#include "llvm/Testing/Support/Error.h"
#include "gtest/gtest.h"

using namespace llvm;
using namespace llvm::object::winmd;

namespace {

TEST(WinMDTest, CodedIndexAndCompressedUIntRoundTrip) {
  SmallVector<uint8_t, 16> Buf;
  const uint32_t Values[] = {0, 1, 0x7F, 0x80, 0x3FFF, 0x4000, 0x1234567};
  for (uint32_t V : Values)
    encodeCompressedUInt(V, Buf);

  size_t Pos = 0;
  for (uint32_t Expected : Values) {
    uint32_t Actual = 0;
    ASSERT_TRUE(decodeCompressedUInt(Buf, Pos, Actual));
    EXPECT_EQ(Actual, Expected);
  }
  EXPECT_EQ(Pos, Buf.size());

  uint32_t Enc =
      encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef, 42);
  auto [Tbl, Row] = decodeCodedIndex(CodedIndexKind::TypeDefOrRef, Enc);
  EXPECT_EQ(Tbl, TableId::TypeRef);
  EXPECT_EQ(Row, 42u);

  uint32_t EncCA = encodeCodedIndex(CodedIndexKind::CustomAttributeType,
                                    TableId::MemberRef, 7);
  auto [CATbl, CARow] =
      decodeCodedIndex(CodedIndexKind::CustomAttributeType, EncCA);
  EXPECT_EQ(CATbl, TableId::MemberRef);
  EXPECT_EQ(CARow, 7u);
}

TEST(WinMDTest, BuildWriteParsePERoundTrip) {
  WinMDBuilder B;
  B.setModule("Contoso.Demo.winmd");
  B.setAssembly("Contoso.Demo", 255, 255, 255, 255,
                afContentType_WindowsRuntime);

  uint32_t MscorlibAR = B.addAssemblyRef("mscorlib", 255, 255, 255, 255, 0);
  uint32_t WfAR = B.addAssemblyRef("Windows.Foundation", 255, 255, 255, 255,
                                   afContentType_WindowsRuntime);

  uint32_t MscorlibScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                            TableId::AssemblyRef, MscorlibAR);
  uint32_t WfScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                      TableId::AssemblyRef, WfAR);

  uint32_t SysObjTR = B.addTypeRef(MscorlibScope, "System", "Object");
  uint32_t SysEnumTR = B.addTypeRef(MscorlibScope, "System", "Enum");
  uint32_t VerAttrTR =
      B.addTypeRef(WfScope, "Windows.Foundation.Metadata", "VersionAttribute");

  // <Module>
  B.addTypeDef(0, "", "<Module>", 0);

  // enum Contoso.Demo.Color : int
  uint32_t EnumTD = B.addTypeDef(
      tdPublic | tdSealed | tdWindowsRuntime, "Contoso.Demo", "Color",
      encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                       SysEnumTR));
  uint8_t I4FieldSig[] = {IMAGE_CEE_CS_CALLCONV_FIELD, ELEMENT_TYPE_I4};
  B.addField(fdPublic | fdSpecialName | fdRTSpecialName, "value__", I4FieldSig);
  uint32_t RedField =
      B.addField(fdPublic | fdStatic | fdLiteral | fdHasDefault, "Red",
                 I4FieldSig);
  uint8_t OneLE[] = {1, 0, 0, 0};
  B.addConstant(
      ELEMENT_TYPE_I4,
      encodeCodedIndex(CodedIndexKind::HasConstant, TableId::Field, RedField),
      OneLE);

  // interface Contoso.Demo.ICalc
  uint32_t ItfTD = B.addTypeDef(
      tdPublic | tdInterface | tdAbstract | tdWindowsRuntime, "Contoso.Demo",
      "ICalc", 0);
  uint8_t AddSig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 2, ELEMENT_TYPE_I4,
                      ELEMENT_TYPE_I4, ELEMENT_TYPE_I4};
  uint32_t AddMD = B.addMethodDef(
      0, miIL, mdPublic | mdVirtual | mdNewSlot | mdAbstract | mdHideBySig,
      "Add", AddSig);
  B.addParam(pdIn, 1, "a");
  B.addParam(pdIn, 2, "b");

  // runtimeclass Contoso.Demo.Calc : System.Object
  uint32_t ClsTD = B.addTypeDef(
      tdPublic | tdSealed | tdWindowsRuntime, "Contoso.Demo", "Calc",
      encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                       SysObjTR));
  uint32_t ImplRow = B.addInterfaceImpl(
      ClsTD, encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeDef,
                              ItfTD));
  uint32_t ClsAddMD = B.addMethodDef(
      0, miRuntime, mdPublic | mdVirtual | mdFinal | mdNewSlot | mdHideBySig,
      "Add", AddSig);
  B.addParam(pdIn, 1, "a");
  B.addParam(pdIn, 2, "b");
  B.addMethodImpl(
      ClsTD,
      encodeCodedIndex(CodedIndexKind::MethodDefOrRef, TableId::MethodDef,
                       ClsAddMD),
      encodeCodedIndex(CodedIndexKind::MethodDefOrRef, TableId::MethodDef,
                       AddMD));

  // CustomAttribute: VersionAttribute(1) on EnumTD & ClsTD
  uint8_t VerCtorSig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 1, ELEMENT_TYPE_VOID,
                          ELEMENT_TYPE_U4};
  uint32_t VerCtorMR = B.addMemberRef(
      encodeCodedIndex(CodedIndexKind::MemberRefParent, TableId::TypeRef,
                       VerAttrTR),
      ".ctor", VerCtorSig);
  uint8_t VerBlob[] = {0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
  uint32_t VerAttrType = encodeCodedIndex(CodedIndexKind::CustomAttributeType,
                                          TableId::MemberRef, VerCtorMR);
  B.addCustomAttribute(
      encodeCodedIndex(CodedIndexKind::HasCustomAttribute, TableId::TypeDef,
                       ClsTD),
      VerAttrType, VerBlob);
  B.addCustomAttribute(
      encodeCodedIndex(CodedIndexKind::HasCustomAttribute, TableId::TypeDef,
                       EnumTD),
      VerAttrType, VerBlob);
  B.addCustomAttribute(
      encodeCodedIndex(CodedIndexKind::HasCustomAttribute,
                       TableId::InterfaceImpl, ImplRow),
      VerAttrType, VerBlob);

  WriteOptions WOpts;
  WOpts.DelaySign = true;
  std::vector<uint8_t> PEBytes = B.serializePE(WOpts);
  ASSERT_GT(PEBytes.size(), 512u);
  EXPECT_EQ(PEBytes[0], 'M');
  EXPECT_EQ(PEBytes[1], 'Z');

  auto ParsedOrErr = parseWinMD(PEBytes);
  ASSERT_THAT_EXPECTED(ParsedOrErr, Succeeded());
  const WinMDFile &F = *ParsedOrErr;

  EXPECT_TRUE(F.HasPEContainer);
  EXPECT_EQ(F.CorFlags, static_cast<uint32_t>(COMIMAGE_FLAGS_ILONLY));
  EXPECT_EQ(F.StrongNameSigSize, 128u);
  EXPECT_TRUE(F.IsCompressed);
  EXPECT_EQ(F.VersionString, "WindowsRuntime 1.4");
  ASSERT_EQ(F.Tables.Modules.size(), 1u);
  EXPECT_EQ(F.getString(F.Tables.Modules[0].Name), "Contoso.Demo.winmd");
  ASSERT_EQ(F.Tables.Assemblies.size(), 1u);
  EXPECT_EQ(F.getString(F.Tables.Assemblies[0].Name), "Contoso.Demo");
  EXPECT_EQ(F.Tables.Assemblies[0].Flags,
            static_cast<uint32_t>(afContentType_WindowsRuntime));
  EXPECT_EQ(F.Tables.AssemblyRefs.size(), 2u);
  EXPECT_EQ(F.Tables.TypeDefs.size(), 4u);
  EXPECT_EQ(F.getString(F.Tables.TypeDefs[1].TypeName), "Color");
  EXPECT_EQ(F.getString(F.Tables.TypeDefs[2].TypeName), "ICalc");
  EXPECT_EQ(F.getString(F.Tables.TypeDefs[3].TypeName), "Calc");
  EXPECT_EQ(F.Tables.Fields.size(), 2u);
  EXPECT_EQ(F.Tables.MethodDefs.size(), 2u);
  EXPECT_EQ(F.Tables.Params.size(), 4u);
  EXPECT_EQ(F.Tables.Constants.size(), 1u);
  EXPECT_EQ(F.Tables.InterfaceImpls.size(), 1u);
  EXPECT_EQ(F.Tables.MethodImpls.size(), 1u);
  EXPECT_EQ(F.Tables.CustomAttributes.size(), 3u);

  // Verify CustomAttribute table was sorted by Parent coded index.
  for (size_t I = 1; I < F.Tables.CustomAttributes.size(); ++I) {
    EXPECT_LE(F.Tables.CustomAttributes[I - 1].Parent,
              F.Tables.CustomAttributes[I].Parent);
  }
}

TEST(WinMDTest, MergeTwoUncompressedCormetaBlobs) {
  auto makeCormeta = [](StringRef ClassName, StringRef MethodName) {
    WinMDBuilder B;
    B.setModule((ClassName + ".obj").str());
    B.setAssembly("TempAsm", 0, 0, 0, 0, afContentType_WindowsRuntime);
    uint32_t MscorlibAR = B.addAssemblyRef("mscorlib", 255, 255, 255, 255, 0);
    uint32_t Scope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                      TableId::AssemblyRef, MscorlibAR);
    uint32_t SysObjTR = B.addTypeRef(Scope, "System", "Object");

    B.addTypeDef(0, "", "<Module>", 0);
    B.addTypeDef(
        tdPublic | tdSealed | tdWindowsRuntime, "Contoso.Merged", ClassName,
        encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                         SysObjTR));
    uint8_t Sig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 1, ELEMENT_TYPE_I4,
                     ELEMENT_TYPE_I4};
    B.addMethodDef(0, miRuntime, mdPublic | mdHideBySig, MethodName, Sig);
    B.addParam(pdIn, 1, "x");

    WriteOptions WOpts;
    WOpts.VersionString = "v4.0.30319";
    WOpts.EmitUncompressed = true; // Simulate cl /ZW #- .cormeta
    return B.serializeMetadata(WOpts);
  };

  std::vector<uint8_t> Blob1 = makeCormeta("Greeter", "Hello");
  std::vector<uint8_t> Blob2 = makeCormeta("Multiplier", "Scale");

  // Confirm inputs parse as raw uncompressed #- metadata.
  auto P1 = parseMetadata(Blob1);
  ASSERT_THAT_EXPECTED(P1, Succeeded());
  EXPECT_FALSE(P1->IsCompressed);
  EXPECT_EQ(P1->VersionString, "v4.0.30319");

  MergeOptions MOpts;
  MOpts.AssemblyName = "CxMerged";
  std::vector<ArrayRef<uint8_t>> Inputs = {Blob1, Blob2};
  auto MergedOrErr = mergeWinMD(Inputs, MOpts);
  ASSERT_THAT_EXPECTED(MergedOrErr, Succeeded());

  auto ParsedOrErr = parseWinMD(*MergedOrErr);
  ASSERT_THAT_EXPECTED(ParsedOrErr, Succeeded());
  const WinMDFile &M = *ParsedOrErr;

  EXPECT_TRUE(M.HasPEContainer);
  EXPECT_TRUE(M.IsCompressed);
  EXPECT_EQ(M.VersionString, "WindowsRuntime 1.4");
  ASSERT_EQ(M.Tables.Assemblies.size(), 1u);
  EXPECT_EQ(M.getString(M.Tables.Assemblies[0].Name), "CxMerged");
  // Deduplicated mscorlib AssemblyRef and System.Object TypeRef!
  EXPECT_EQ(M.Tables.AssemblyRefs.size(), 1u);
  EXPECT_EQ(M.Tables.TypeRefs.size(), 1u);
  // <Module> + Greeter + Multiplier
  ASSERT_EQ(M.Tables.TypeDefs.size(), 3u);
  EXPECT_EQ(M.getString(M.Tables.TypeDefs[1].TypeName), "Greeter");
  EXPECT_EQ(M.getString(M.Tables.TypeDefs[2].TypeName), "Multiplier");
  ASSERT_EQ(M.Tables.MethodDefs.size(), 2u);
  EXPECT_EQ(M.getString(M.Tables.MethodDefs[0].Name), "Hello");
  EXPECT_EQ(M.getString(M.Tables.MethodDefs[1].Name), "Scale");
  ASSERT_EQ(M.Tables.Params.size(), 2u);
  EXPECT_EQ(M.getString(M.Tables.Params[0].Name), "x");
}

TEST(WinMDTest, MergeRejectDuplicateRemoveInternalAndValidate) {
  auto makeWinMD = [](StringRef NS, StringRef TypeName, bool IsInternal,
                      StringRef RefNS = "", StringRef RefType = "") {
    WinMDBuilder B;
    B.setModule((NS + ".winmd").str());
    B.setAssembly(NS, 255, 255, 255, 255, afContentType_WindowsRuntime);
    uint32_t MscorlibAR = B.addAssemblyRef("mscorlib", 255, 255, 255, 255, 0);
    uint32_t WfAR = B.addAssemblyRef("Windows.Foundation", 255, 255, 255, 255,
                                     afContentType_WindowsRuntime);
    uint32_t MscorlibScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                              TableId::AssemblyRef, MscorlibAR);
    uint32_t WfScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                        TableId::AssemblyRef, WfAR);
    uint32_t SysObjTR = B.addTypeRef(MscorlibScope, "System", "Object");

    B.addTypeDef(0, "", "<Module>", 0);
    uint32_t TD = B.addTypeDef(
        tdPublic | tdSealed | tdWindowsRuntime, NS, TypeName,
        encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                         SysObjTR));

    if (!RefType.empty()) {
      uint32_t RefAR = B.addAssemblyRef(RefNS, 255, 255, 255, 255,
                                        afContentType_WindowsRuntime);
      uint32_t RefScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                           TableId::AssemblyRef, RefAR);
      uint32_t RefTR = B.addTypeRef(RefScope, RefNS, RefType);
      SmallVector<uint8_t, 16> Sig;
      Sig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS);
      Sig.push_back(0);
      Sig.push_back(ELEMENT_TYPE_CLASS);
      encodeCompressedUInt(encodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                            TableId::TypeRef, RefTR),
                           Sig);
      B.addMethodDef(0, miRuntime, mdPublic | mdHideBySig, "GetRef", Sig);
    }

    if (IsInternal) {
      uint32_t IntAttrTR = B.addTypeRef(
          WfScope, "Windows.Foundation.Metadata", "InternalAttribute");
      uint8_t CtorSig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 0, ELEMENT_TYPE_VOID};
      uint32_t CtorMR = B.addMemberRef(
          encodeCodedIndex(CodedIndexKind::MemberRefParent, TableId::TypeRef,
                           IntAttrTR),
          ".ctor", CtorSig);
      uint8_t EmptyBlob[] = {0x01, 0x00, 0x00, 0x00};
      B.addCustomAttribute(
          encodeCodedIndex(CodedIndexKind::HasCustomAttribute, TableId::TypeDef,
                           TD),
          encodeCodedIndex(CodedIndexKind::CustomAttributeType,
                           TableId::MemberRef, CtorMR),
          EmptyBlob);
    }
    return B.serializePE();
  };

  std::vector<uint8_t> CorePublic = makeWinMD("Contoso.Core", "Token", false);
  std::vector<uint8_t> CoreInternal =
      makeWinMD("Contoso.Core", "SecretHelper", true);
  std::vector<uint8_t> CoreDup = makeWinMD("Contoso.Core", "Token", false);
  std::vector<uint8_t> UIRef =
      makeWinMD("Contoso.UI", "Badge", false, "Contoso.Core", "Token");
  std::vector<uint8_t> UIBadRef =
      makeWinMD("Contoso.UI", "Broken", false, "Contoso.Core", "MissingType");

  // 1. RejectDuplicateTypes detects duplicate Contoso.Core.Token.
  {
    MergeOptions Opts;
    Opts.AssemblyName = "Contoso";
    Opts.RejectDuplicateTypes = true;
    std::vector<ArrayRef<uint8_t>> Blobs = {CorePublic, CoreDup};
    auto Res = mergeWinMD(Blobs, Opts);
    EXPECT_THAT_EXPECTED(Res, Failed());
  }

  // 2. RemoveInternal strips SecretHelper while resolving Badge -> Token locally.
  {
    MergeOptions Opts;
    Opts.AssemblyName = "Contoso";
    Opts.RemoveInternal = true;
    std::vector<ArrayRef<uint8_t>> Blobs = {CorePublic, CoreInternal, UIRef};
    auto Res = mergeWinMD(Blobs, Opts);
    ASSERT_THAT_EXPECTED(Res, Succeeded());
    auto Parsed = parseWinMD(*Res);
    ASSERT_THAT_EXPECTED(Parsed, Succeeded());
    // <Module> + Token + Badge (SecretHelper stripped!)
    ASSERT_EQ(Parsed->Tables.TypeDefs.size(), 3u);
    EXPECT_EQ(Parsed->getString(Parsed->Tables.TypeDefs[1].TypeName), "Token");
    EXPECT_EQ(Parsed->getString(Parsed->Tables.TypeDefs[2].TypeName), "Badge");
    // Reference validation passes with zero unresolved references.
    auto Errs = validateWinMDReferences(*Parsed, {}, /*Partial=*/false);
    EXPECT_TRUE(Errs.empty());
  }

  // 3. Namespace partitioning splits Contoso.UI and redirects TypeRef to
  //    Contoso.Core; validation detects MissingType.
  {
    MergeOptions Opts;
    Opts.AssemblyName = "Contoso.UI";
    Opts.NamespaceFilter = "Contoso.UI";
    Opts.ExternalPartitions["Contoso.Core"] = "Contoso.Core";
    Opts.ExternalPartitions["Contoso.UI"] = "Contoso.UI";
    std::vector<ArrayRef<uint8_t>> Blobs = {CorePublic, UIBadRef};
    auto Res = mergeWinMD(Blobs, Opts);
    ASSERT_THAT_EXPECTED(Res, Succeeded());
    auto ParsedUI = parseWinMD(*Res);
    ASSERT_THAT_EXPECTED(ParsedUI, Succeeded());
    auto ParsedCore = parseWinMD(CorePublic);
    ASSERT_THAT_EXPECTED(ParsedCore, Succeeded());

    SmallVector<const WinMDFile *, 2> Refs = {&*ParsedCore};
    auto Errs = validateWinMDReferences(*ParsedUI, Refs, /*Partial=*/true);
    ASSERT_EQ(Errs.size(), 1u);
    EXPECT_EQ(Errs[0].Namespace, "Contoso.Core");
    EXPECT_EQ(Errs[0].Name, "MissingType");
  }
}

} // namespace
