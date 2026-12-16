//===- WinMDTest.cpp - Tests for llvm::object::winmd ----------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Object/WinMD.h"
#include "llvm/Support/Base64.h"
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

TEST(WinMDTest, MetadataMachineCorFlagsNestedClassAndPublicKeyToken) {
  WinMDBuilder B;
  B.setModule("Nested.winmd");
  B.setAssembly("Nested", 255, 255, 255, 255, afContentType_WindowsRuntime);
  B.addTypeDef(0, "", "<Module>", 0);
  uint32_t OuterTD = B.addTypeDef(tdPublic | tdWindowsRuntime, "Contoso",
                                  "Outer", 0);
  uint32_t InnerTD = B.addTypeDef(tdNestedPublic | tdWindowsRuntime, "",
                                  "Inner", 0);
  B.addNestedClass(InnerTD, OuterTD);

  std::vector<uint8_t> PE = B.serializePE();
  auto Parsed = parseWinMD(PE);
  ASSERT_THAT_EXPECTED(Parsed, Succeeded());
  EXPECT_TRUE(Parsed->HasPEContainer);
  EXPECT_EQ(Parsed->Machine, 0x014Cu); // IMAGE_FILE_MACHINE_I386
  EXPECT_EQ(Parsed->CorFlags, static_cast<uint32_t>(COMIMAGE_FLAGS_ILONLY));
  EXPECT_EQ(Parsed->VersionString, "WindowsRuntime 1.4");
  ASSERT_EQ(Parsed->Tables.NestedClasses.size(), 1u);
  EXPECT_EQ(Parsed->Tables.NestedClasses[0].NestedClass, InnerTD);
  EXPECT_EQ(Parsed->Tables.NestedClasses[0].EnclosingClass, OuterTD);
}

TEST(WinMDTest, StrongNameKeyParseSignAndVerify1024And2048) {
  // Freshly generated 1024-bit and 2048-bit RSA test keys (sn.exe -k / -p).
  static constexpr const char *kKey1024B64 =
      "BwIAAAAkAABSU0EyAAQAAAEAAQDtLIn5x+qZjd5eoZTpOhL4LxPu6K6n0EpUS5JQi5SyLGRF"
      "T6pr+XGVN3SqVh5Y4CUw5K3J9TTYRbtDrsQLZPuGJDEoi0+ZU3POnyHHjdKZ7c6+nB0GNJaM"
      "HgRIoWNosU2j9OgEtOiu8MZlXk6MjS56cFa/dvjery5gjMU5on94se/4ruOzFy+OLYnDEiOK"
      "eBbeO8LfYn/Mb6u3R4SrinGdX0ehqZ02MIuILdmpFROpxma1tKKUXZTfcCuptBJaCs/jn5rn"
      "pom4vSdaYYbXZ1ObZqdFtzjj09bEvbgZttcsAl8jYJJX2qfrJNwuVllXXFepEYLZ5YK6Wda+"
      "SHHYE3DbxZOF5TNg737N1Wx8GY49jLoYq3CjBs1VxOd6cvs2pv97Goyu2prSVH3iNhLF2Nxe"
      "1yhIqlxL4//qqvdS+pMmE3NKeB6cFd6Z8Jhej1ve4prmbGELr8CWZDPpfzOxmJZTDuO5i9RT"
      "grdT47XkkMoquwiOt6uDfCeMnRQoWW7+P89iBPdRlCaTeNMU9i6JYfRyD0JxsF/sjV/wge82"
      "kzWzdOkGMS2s4Y6mHbyBqYmYQAn7bcNr/JBNsH8nxYppdeUMAVWBEC0RBccWPTT17Qrt+9e0"
      "vfgNHqM1QfgrON4RxJ9jLVITVrHpEbfKV9i49uFwimzRkOqQKUB+n0TrUxqb7yLiyR2KjY9q"
      "kF+FF7dLaKgjtplCWPYSvn1ZWh9AqpKSUS2Wqc2gXCJQ+HS0puqTucduJizW31sN4FrLyZd3"
      "h3o=";
  static constexpr const char *kPub1024B64 =
      "ACQAAASAAACUAAAABgIAAAAkAABSU0ExAAQAAAEAAQDtLIn5x+qZjd5eoZTpOhL4LxPu6K6n"
      "0EpUS5JQi5SyLGRFT6pr+XGVN3SqVh5Y4CUw5K3J9TTYRbtDrsQLZPuGJDEoi0+ZU3POnyHH"
      "jdKZ7c6+nB0GNJaMHgRIoWNosU2j9OgEtOiu8MZlXk6MjS56cFa/dvjery5gjMU5on94sQ==";
  static constexpr const char *kKey2048B64 =
      "BwIAAAAkAABSU0EyAAgAAAEAAQCF1M1DXI7yLpHwYOE+J/T/19JYWwDKwReJzY4csCkmEnzn"
      "jRQOSmAtTFilLIdS9ity64R8rm3b06LJvm35PUh9a4+lFvZimJ8mNEp3iAA7Vl5gEmgDWP4a"
      "HvTfOkZvPOKtmXMQKzXm9N22EjC9d1DadSNQSjELiueiyXHy7oGml4l1IUIvKx/S1pP7C4b9"
      "xbS3TITnunXvftiOnyIsziDMmLrrXBov32CZ0XAkjzjDZAr1Pt8bLlxgFO1B3xUB3pbJNLEb"
      "/CMepTUtO9lmAiBWzArd4swfTPCPvH9L+Ogwh0kd9ntcSF2KYimgkWR+5Hh0qR01KSG0ViLt"
      "ivZ1N6bR1xFlvm4JIHQG8aREwM1lZS9H4BWs2sQrIs4DDNH1I3cRIjIMlXzsho2QaZRRqBcX"
      "5Z5DIC93Zf2o22sRUr3ys1TY86v3X4k1NvUQNU3SfZbCc8VExzBA1JXSp5TuI0aqXmvgvnOM"
      "7Macef+tH32zhzL+9r3bVZw2vSkUKSM7FvYDeVDQMgA+2YW2mfiluh297T6Bl1uHrCx8kHkT"
      "SvYmeO7oZ7AbQdyNh813NMik4pB1yxmeJmYypNhCPLYUZ0akdCVKWMCJoV+UCsk8DOBo26n8"
      "CZdz23DpmQZX7HY/u6zfrqoaLwS9EDt2AM0pObh7+ZNuOccUTT6KLlrYOzkY2t2QmATBfyHG"
      "qY8sJA4XvaArr44W6XsxLCQqgyxO3Ri027RVZTqvNEBZ6oe8TumL3H5gchl+9MOITk4OGzVa"
      "xSnu5BvaR875g/BwLLao7U5BtxmckzQ2Q5yZtqWHMVGySSSoXYkqzhCpxdkxMMMC9rQri9fz"
      "TRf6Vf38TEWAj+p4wRT3U1Oc/qaS2TxqZu1dcUW8UYRKcf72Rt8aK4U7rYX9qd0EiSHzf8E6"
      "bZAYndNlMjsBIA/CwIg2suLT8huxPs3OK17/6AG+QGPbFRo8/unWjLuZtlTC4gaz7YXBFcaE"
      "1LGnT2LR9+gQMazYEkkb4PFSixZbvtq341VKgDYA/kwD4DeDVGGX0gicUnYwijvLsfWUzjLf"
      "q2DtChZi1itIsOyhLYN5XJ1g7ChX1ITpItHQEb7xco2vBQyoATFinhUAXzMF9XLwnBHpMhP0"
      "9XIQJ1OjDbibKq/4G/qkkpP2rkwyujONLR/hCw9Po1mNZB20sR+VgzkJxhjCMbx07HShQ43y"
      "AIOE5i43GMtqTyvPijzMXP3qbIMA70peZtsRdUhe+mEMuybREJmD0Sr1QE526Pt1K/WYsBgA"
      "TKYfTy7u9WWPWiu/7GSxQFXqRyAdxoDy8ZBw6wWGmiiZQoQJ0ATcBNXoGDTgfx5/suicHAR/"
      "bYzaDASXj4CGSa6QLe4Xt4IkehpOff2JGNuONA1aPPcHRTE2qtue2Fmrhb5sLctf0Kz+6k14"
      "kZMiEnpHU9UKaYJHirc7ouw9URz9dOjSTGxTtUOUriMCyU/jo8Pt5M3usG771pGDASqNZwPE"
      "7dBNZVD/Tbf/YhRsu76Fk/I3yzd3g20B9kGHMgdb/f0mhWk26c4=";
  static constexpr const char *kPub2048B64 =
      "ACQAAASAAAAUAQAABgIAAAAkAABSU0ExAAgAAAEAAQCF1M1DXI7yLpHwYOE+J/T/19JYWwDK"
      "wReJzY4csCkmEnznjRQOSmAtTFilLIdS9ity64R8rm3b06LJvm35PUh9a4+lFvZimJ8mNEp3"
      "iAA7Vl5gEmgDWP4aHvTfOkZvPOKtmXMQKzXm9N22EjC9d1DadSNQSjELiueiyXHy7oGml4l1"
      "IUIvKx/S1pP7C4b9xbS3TITnunXvftiOnyIsziDMmLrrXBov32CZ0XAkjzjDZAr1Pt8bLlxg"
      "FO1B3xUB3pbJNLEb/CMepTUtO9lmAiBWzArd4swfTPCPvH9L+Ogwh0kd9ntcSF2KYimgkWR+"
      "5Hh0qR01KSG0ViLtivZ1N6bR";

  auto decodeB64 = [](StringRef S) {
    std::vector<char> Raw;
    EXPECT_THAT_ERROR(decodeBase64(S, Raw), Succeeded());
    return std::vector<uint8_t>(Raw.begin(), Raw.end());
  };

  auto Key1024Bytes = decodeB64(kKey1024B64);
  auto Pub1024Bytes = decodeB64(kPub1024B64);
  auto Key2048Bytes = decodeB64(kKey2048B64);
  auto Pub2048Bytes = decodeB64(kPub2048B64);

  auto K1024 = parseStrongNameKey(Key1024Bytes);
  ASSERT_THAT_EXPECTED(K1024, Succeeded());
  EXPECT_TRUE(K1024->HasPrivateKey);
  EXPECT_EQ(K1024->BitLen, 1024u);
  EXPECT_EQ(K1024->PubExp, 65537u);
  EXPECT_EQ(K1024->PublicKeyBlob, Pub1024Bytes);

  // Verify ECMA-335 PublicKeyToken matches sn.exe -tp (523593af7764c1b2).
  auto Tok1024 = computePublicKeyToken(K1024->PublicKeyBlob);
  const std::array<uint8_t, 8> ExpectedTok1024 = {0x52, 0x35, 0x93, 0xAF,
                                                  0x77, 0x64, 0xC1, 0xB2};
  EXPECT_EQ(Tok1024, ExpectedTok1024);

  // Also test parsing ECMA PublicKeyBlob and raw CryptoAPI PUBLICKEYBLOB.
  auto P1024 = parseStrongNameKey(Pub1024Bytes);
  ASSERT_THAT_EXPECTED(P1024, Succeeded());
  EXPECT_FALSE(P1024->HasPrivateKey);
  EXPECT_EQ(P1024->BitLen, 1024u);
  EXPECT_EQ(P1024->PublicKeyBlob, Pub1024Bytes);

  auto RawPub1024 = parseStrongNameKey(ArrayRef<uint8_t>(Pub1024Bytes).drop_front(12));
  ASSERT_THAT_EXPECTED(RawPub1024, Succeeded());
  EXPECT_FALSE(RawPub1024->HasPrivateKey);
  EXPECT_EQ(RawPub1024->PublicKeyBlob, Pub1024Bytes);

  auto K2048 = parseStrongNameKey(Key2048Bytes);
  ASSERT_THAT_EXPECTED(K2048, Succeeded());
  EXPECT_TRUE(K2048->HasPrivateKey);
  EXPECT_EQ(K2048->BitLen, 2048u);
  EXPECT_EQ(K2048->PublicKeyBlob, Pub2048Bytes);
  auto Tok2048 = computePublicKeyToken(K2048->PublicKeyBlob);
  const std::array<uint8_t, 8> ExpectedTok2048 = {0xF7, 0x39, 0x7E, 0x93,
                                                  0xA5, 0x2F, 0x12, 0xD0};
  EXPECT_EQ(Tok2048, ExpectedTok2048);

  // Malformed / truncated keys must fail cleanly.
  uint8_t Junk[] = {1, 2, 3, 4, 5, 6, 7, 8};
  EXPECT_THAT_EXPECTED(parseStrongNameKey(Junk), Failed());
  EXPECT_THAT_EXPECTED(
      parseStrongNameKey(ArrayRef<uint8_t>(Key1024Bytes).take_front(100)),
      Failed());

  auto makeUnsignedWinMD = [](const StrongNameKey &K) {
    WinMDBuilder B;
    B.setModule("SignedTest.winmd");
    B.setAssembly("SignedTest", 1, 0, 0, 0,
                  afContentType_WindowsRuntime | afPublicKey, K.PublicKeyBlob);
    B.addTypeDef(0, "", "<Module>", 0);
    B.addTypeDef(tdPublic | tdWindowsRuntime, "Contoso", "Demo", 0);
    WriteOptions WOpts;
    WOpts.StrongNameSigSize = K.BitLen / 8;
    return B.serializePE(WOpts);
  };

  // serializePE must NOT set COMIMAGE_FLAGS_STRONGNAMESIGNED prematurely.
  std::vector<uint8_t> PE1024 = makeUnsignedWinMD(*K1024);
  {
    auto PreParsed = parseWinMD(PE1024);
    ASSERT_THAT_EXPECTED(PreParsed, Succeeded());
    EXPECT_EQ(PreParsed->CorFlags & COMIMAGE_FLAGS_STRONGNAMESIGNED, 0u);
    EXPECT_EQ(PreParsed->StrongNameSigSize, 128u);
  }
  // Failed signWinMDPE (e.g. bad modulus) must not mutate PEData.
  {
    StrongNameKey BadKey = *K1024;
    std::fill(BadKey.Modulus.begin(), BadKey.Modulus.end(), 0);
    std::vector<uint8_t> Copy = PE1024;
    EXPECT_THAT_ERROR(signWinMDPE(Copy, BadKey), Failed());
    EXPECT_EQ(Copy, PE1024);
  }

  // Sign & verify 1024-bit PE.
  ASSERT_THAT_ERROR(signWinMDPE(PE1024, *K1024), Succeeded());
  ASSERT_THAT_ERROR(verifyWinMDPE(PE1024), Succeeded());
  auto Parsed1024 = parseWinMD(PE1024);
  ASSERT_THAT_EXPECTED(Parsed1024, Succeeded());
  EXPECT_NE(Parsed1024->CorFlags & COMIMAGE_FLAGS_STRONGNAMESIGNED, 0u);
  EXPECT_EQ(Parsed1024->StrongNameSigSize, 128u);

  // Tampering a byte invalidates verification.
  std::vector<uint8_t> Tampered = PE1024;
  Tampered.back() ^= 0x01;
  EXPECT_THAT_ERROR(verifyWinMDPE(Tampered), Failed());

  // Sign & verify 2048-bit PE, and verify CRT matches direct modExp fallback!
  std::vector<uint8_t> PE2048CRT = makeUnsignedWinMD(*K2048);
  std::vector<uint8_t> PE2048Direct = PE2048CRT;
  ASSERT_THAT_ERROR(signWinMDPE(PE2048CRT, *K2048), Succeeded());
  ASSERT_THAT_ERROR(verifyWinMDPE(PE2048CRT), Succeeded());

  StrongNameKey DirectKey = *K2048;
  DirectKey.Prime1.clear();
  ASSERT_THAT_ERROR(signWinMDPE(PE2048Direct, DirectKey), Succeeded());
  EXPECT_EQ(PE2048CRT, PE2048Direct);
}

TEST(WinMDTest, MergeExactPartitionFilterDemandPruningAndKeepOnlyInternal) {
  // Build a single multi-namespace WinMD containing:
  //   - Contoso.Core.PublicItem (references Contoso.ExternalA.HelperA)
  //   - Contoso.Core.InternalItem ([internal])
  //   - Contoso.Core.Sub.ChildItem (references Contoso.ExternalB.HelperB)
  WinMDBuilder B;
  B.setModule("Multi.winmd");
  B.setAssembly("Multi", 255, 255, 255, 255, afContentType_WindowsRuntime);
  uint32_t MscorlibAR = B.addAssemblyRef("mscorlib", 255, 255, 255, 255, 0);
  uint32_t WfAR = B.addAssemblyRef("Windows.Foundation", 255, 255, 255, 255,
                                   afContentType_WindowsRuntime);
  uint32_t ExtAAR = B.addAssemblyRef("Contoso.ExternalA", 255, 255, 255, 255,
                                     afContentType_WindowsRuntime);
  uint32_t ExtBAR = B.addAssemblyRef("Contoso.ExternalB", 255, 255, 255, 255,
                                     afContentType_WindowsRuntime);

  uint32_t MscorlibScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                            TableId::AssemblyRef, MscorlibAR);
  uint32_t WfScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                      TableId::AssemblyRef, WfAR);
  uint32_t ExtAScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                        TableId::AssemblyRef, ExtAAR);
  uint32_t ExtBScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                        TableId::AssemblyRef, ExtBAR);

  uint32_t SysObjTR = B.addTypeRef(MscorlibScope, "System", "Object");
  uint32_t HelperATR = B.addTypeRef(ExtAScope, "Contoso.ExternalA", "HelperA");
  uint32_t HelperBTR = B.addTypeRef(ExtBScope, "Contoso.ExternalB", "HelperB");
  uint32_t IntAttrTR = B.addTypeRef(WfScope, "Windows.Foundation.Metadata",
                                    "InternalAttribute");

  B.addTypeDef(0, "", "<Module>", 0);

  auto addMethodReturningTR = [&](StringRef Name, uint32_t TR) {
    SmallVector<uint8_t, 16> Sig;
    Sig.push_back(IMAGE_CEE_CS_CALLCONV_HASTHIS);
    Sig.push_back(0);
    Sig.push_back(ELEMENT_TYPE_CLASS);
    encodeCompressedUInt(
        encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef, TR),
        Sig);
    B.addMethodDef(0, miRuntime, mdPublic | mdHideBySig, Name, Sig);
  };

  B.addTypeDef(tdPublic | tdSealed | tdWindowsRuntime, "Contoso.Core",
               "PublicItem",
               encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                                SysObjTR));
  addMethodReturningTR("GetA", HelperATR);

  uint32_t IntTD = B.addTypeDef(
      tdPublic | tdSealed | tdWindowsRuntime, "Contoso.Core", "InternalItem",
      encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                       SysObjTR));
  uint8_t CtorSig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 0, ELEMENT_TYPE_VOID};
  uint32_t CtorMR = B.addMemberRef(
      encodeCodedIndex(CodedIndexKind::MemberRefParent, TableId::TypeRef,
                       IntAttrTR),
      ".ctor", CtorSig);
  uint8_t EmptyCA[] = {0x01, 0x00, 0x00, 0x00};
  B.addCustomAttribute(
      encodeCodedIndex(CodedIndexKind::HasCustomAttribute, TableId::TypeDef,
                       IntTD),
      encodeCodedIndex(CodedIndexKind::CustomAttributeType, TableId::MemberRef,
                       CtorMR),
      EmptyCA);

  B.addTypeDef(tdPublic | tdSealed | tdWindowsRuntime, "Contoso.Core.Sub",
               "ChildItem",
               encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeRef,
                                SysObjTR));
  addMethodReturningTR("GetB", HelperBTR);

  std::vector<uint8_t> MultiBytes = B.serializePE();

  // 1. Exact partition filtering + demand-driven pruning for Contoso.Core:
  //    Must NOT include Contoso.Core.Sub.ChildItem AND must NOT include
  //    Contoso.ExternalB / HelperB!
  {
    MergeOptions Opts;
    Opts.AssemblyName = "Contoso.Core";
    Opts.NamespaceFilter = "Contoso.Core";
    Opts.ExternalPartitions["Contoso.Core"] = "Contoso.Core";
    Opts.ExternalPartitions["Contoso.Core.Sub"] = "Contoso.Core.Sub";
    std::vector<ArrayRef<uint8_t>> Blobs = {MultiBytes};
    auto Out = mergeWinMD(Blobs, Opts);
    ASSERT_THAT_EXPECTED(Out, Succeeded());
    auto Parsed = parseWinMD(*Out);
    ASSERT_THAT_EXPECTED(Parsed, Succeeded());

    // <Module> + PublicItem + InternalItem (NO ChildItem!)
    ASSERT_EQ(Parsed->Tables.TypeDefs.size(), 3u);
    EXPECT_EQ(Parsed->getString(Parsed->Tables.TypeDefs[1].TypeName),
              "PublicItem");
    EXPECT_EQ(Parsed->getString(Parsed->Tables.TypeDefs[2].TypeName),
              "InternalItem");

    // HelperB & Contoso.ExternalB must be pruned!
    for (const auto &TR : Parsed->Tables.TypeRefs)
      EXPECT_NE(Parsed->getString(TR.TypeName), "HelperB");
    for (const auto &AR : Parsed->Tables.AssemblyRefs)
      EXPECT_NE(Parsed->getString(AR.Name), "Contoso.ExternalB");
  }

  // 2. KeepOnlyInternal keeps ONLY InternalItem.
  {
    MergeOptions Opts;
    Opts.AssemblyName = "Contoso.Internal";
    Opts.KeepOnlyInternal = true;
    std::vector<ArrayRef<uint8_t>> Blobs = {MultiBytes};
    auto Out = mergeWinMD(Blobs, Opts);
    ASSERT_THAT_EXPECTED(Out, Succeeded());
    auto Parsed = parseWinMD(*Out);
    ASSERT_THAT_EXPECTED(Parsed, Succeeded());
    ASSERT_EQ(Parsed->Tables.TypeDefs.size(), 2u);
    EXPECT_EQ(Parsed->getString(Parsed->Tables.TypeDefs[1].TypeName),
              "InternalItem");
  }
}

TEST(WinMDTest, MalformedInputsAndSharedHelpers) {
  // 1. Truncated BSJB root header must return Error cleanly (no unchecked
  //    Expected assertions).
  uint8_t TruncBSJB[] = {'B', 'S', 'J', 'B', 1, 0, 1, 0, 0, 0,
                         0,   0,   12,  0,   0, 0, 'v', '4', 0, 0};
  EXPECT_THAT_EXPECTED(parseMetadata(TruncBSJB), Failed());

  // 2. Truncated #~ table stream header & huge row count must fail without OOM.
  {
    WinMDBuilder B;
    B.setModule("Tiny.winmd");
    B.addTypeDef(0, "", "<Module>", 0);
    std::vector<uint8_t> Meta = B.serializeMetadata();
    auto Good = parseMetadata(Meta);
    ASSERT_THAT_EXPECTED(Good, Succeeded());
    ASSERT_FALSE(Good->Streams.empty());
    EXPECT_EQ(Good->Streams[0].Name, "#~");

    // Truncate #~ stream mid-header.
    std::vector<uint8_t> BadHeader = Meta;
    uint32_t TblOff = Good->Streams[0].Offset;
    // Shrink stream size in header or truncate buffer right inside #~ header.
    BadHeader.resize(TblOff + 10);
    EXPECT_THAT_EXPECTED(parseMetadata(BadHeader), Failed());

    // Inflate Module row count to 0x7FFFFFFF to verify bounds check before
    // reserve().
    std::vector<uint8_t> HugeRows = Meta;
    uint32_t RowCntOff = TblOff + 24;
    ASSERT_LE(RowCntOff + 4, HugeRows.size());
    HugeRows[RowCntOff + 0] = 0xFF;
    HugeRows[RowCntOff + 1] = 0xFF;
    HugeRows[RowCntOff + 2] = 0xFF;
    HugeRows[RowCntOff + 3] = 0x7F;
    EXPECT_THAT_EXPECTED(parseMetadata(HugeRows), Failed());
  }

  // 3. Overflowed PEOffset (0xFFFFFFF0) in MZ header must fail cleanly.
  {
    std::vector<uint8_t> BadPE(0x80, 0);
    BadPE[0] = 'M';
    BadPE[1] = 'Z';
    BadPE[0x3C] = 0xF0;
    BadPE[0x3D] = 0xFF;
    BadPE[0x3E] = 0xFF;
    BadPE[0x3F] = 0xFF;
    EXPECT_THAT_EXPECTED(parseWinMD(BadPE), Failed());
  }

  // 4. Conflicting RemoveInternal + KeepOnlyInternal must fail cleanly.
  {
    WinMDBuilder B;
    B.setModule("M.winmd");
    B.addTypeDef(0, "", "<Module>", 0);
    std::vector<uint8_t> PE = B.serializePE();
    MergeOptions Opts;
    Opts.RemoveInternal = true;
    Opts.KeepOnlyInternal = true;
    std::vector<ArrayRef<uint8_t>> Blobs = {PE};
    EXPECT_THAT_EXPECTED(mergeWinMD(Blobs, Opts), Failed());
  }

  // 5. SerString round-trip & null sentinel.
  {
    SmallVector<uint8_t, 32> Buf;
    encodeSerString(Buf, "Contoso.Demo");
    Buf.push_back(0xFF);
    size_t Pos = 0;
    std::optional<StringRef> Out;
    ASSERT_TRUE(decodeSerString(Buf, Pos, Out));
    ASSERT_TRUE(Out.has_value());
    EXPECT_EQ(*Out, "Contoso.Demo");
    ASSERT_TRUE(decodeSerString(Buf, Pos, Out));
    EXPECT_FALSE(Out.has_value());
    EXPECT_EQ(Pos, Buf.size());
  }

  // 6. resolveCustomAttributeType supports MethodDef as well as MemberRef.
  {
    WinMDBuilder B;
    B.setModule("Attr.winmd");
    B.addTypeDef(0, "", "<Module>", 0);
    uint32_t AttrTD =
        B.addTypeDef(tdPublic | tdWindowsRuntime, "My.NS", "LocalAttr", 0);
    uint8_t CtorSig[] = {IMAGE_CEE_CS_CALLCONV_HASTHIS, 0, ELEMENT_TYPE_VOID};
    uint32_t CtorMD =
        B.addMethodDef(0, miIL, mdPublic | mdSpecialName | mdRTSpecialName,
                       ".ctor", CtorSig);
    uint32_t TargetTD =
        B.addTypeDef(tdPublic | tdWindowsRuntime, "My.NS", "Target", 0);
    uint8_t EmptyCA[] = {0x01, 0x00, 0x00, 0x00};
    B.addCustomAttribute(
        encodeCodedIndex(CodedIndexKind::HasCustomAttribute, TableId::TypeDef,
                         TargetTD),
        encodeCodedIndex(CodedIndexKind::CustomAttributeType,
                         TableId::MethodDef, CtorMD),
        EmptyCA);
    auto Parsed = parseMetadata(B.serializeMetadata());
    ASSERT_THAT_EXPECTED(Parsed, Succeeded());
    ASSERT_EQ(Parsed->Tables.CustomAttributes.size(), 1u);
    auto Info =
        Parsed->resolveCustomAttributeType(Parsed->Tables.CustomAttributes[0].Type);
    ASSERT_TRUE(Info.has_value());
    EXPECT_EQ(Info->Namespace, "My.NS");
    EXPECT_EQ(Info->Name, "LocalAttr");
    auto ResolvedTD = Parsed->resolveTypeDefOrRef(encodeCodedIndex(
        CodedIndexKind::TypeDefOrRef, TableId::TypeDef, AttrTD));
    EXPECT_EQ(ResolvedTD.first, "My.NS");
    EXPECT_EQ(ResolvedTD.second, "LocalAttr");
  }
}

} // namespace
