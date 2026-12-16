//===- WinMD.h - ECMA-335 Windows Metadata (.winmd) library -----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Reader, builder, PE32 writer, and metadata merger for ECMA-335 Windows
// Runtime Metadata (.winmd) and COFF .cormeta sections.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_OBJECT_WINMD_H
#define LLVM_OBJECT_WINMD_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/Error.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace llvm {
namespace object {
namespace winmd {

/// ECMA-335 Metadata Table IDs (Partition II.22).
enum TableId : uint8_t {
  Module = 0x00,
  TypeRef = 0x01,
  TypeDef = 0x02,
  FieldPtr = 0x03,
  Field = 0x04,
  MethodPtr = 0x05,
  MethodDef = 0x06,
  ParamPtr = 0x07,
  Param = 0x08,
  InterfaceImpl = 0x09,
  MemberRef = 0x0A,
  Constant = 0x0B,
  CustomAttribute = 0x0C,
  FieldMarshal = 0x0D,
  DeclSecurity = 0x0E,
  ClassLayout = 0x0F,
  FieldLayout = 0x10,
  StandAloneSig = 0x11,
  EventMap = 0x12,
  EventPtr = 0x13,
  Event = 0x14,
  PropertyMap = 0x15,
  PropertyPtr = 0x16,
  Property = 0x17,
  MethodSemantics = 0x18,
  MethodImpl = 0x19,
  ModuleRef = 0x1A,
  TypeSpec = 0x1B,
  ImplMap = 0x1C,
  FieldRVA = 0x1D,
  ENCLog = 0x1E,
  ENCMap = 0x1F,
  Assembly = 0x20,
  AssemblyProcessor = 0x21,
  AssemblyOS = 0x22,
  AssemblyRef = 0x23,
  AssemblyRefProcessor = 0x24,
  AssemblyRefOS = 0x25,
  File = 0x26,
  ExportedType = 0x27,
  ManifestResource = 0x28,
  NestedClass = 0x29,
  GenericParam = 0x2A,
  MethodSpec = 0x2B,
  GenericParamConstraint = 0x2C,
  NumTables = 0x2D
};

/// ECMA-335 Coded Index families (Partition II.24.2.6).
enum class CodedIndexKind : uint8_t {
  TypeDefOrRef,
  HasConstant,
  HasCustomAttribute,
  HasFieldMarshal,
  HasDeclSecurity,
  MemberRefParent,
  HasSemantics,
  MethodDefOrRef,
  MemberForwarded,
  Implementation,
  CustomAttributeType,
  ResolutionScope,
  TypeOrMethodDef,
};

/// IMAGE_COR20_HEADER flags.
enum CorImageFlags : uint32_t {
  COMIMAGE_FLAGS_ILONLY = 0x00000001,
  COMIMAGE_FLAGS_32BITREQUIRED = 0x00000002,
  COMIMAGE_FLAGS_STRONGNAMESIGNED = 0x00000008,
};

/// TypeDef Flags (CorTypeAttr, ECMA-335 II.23.1.15 + WinRT).
enum TypeAttributes : uint32_t {
  tdNotPublic = 0x00000000,
  tdPublic = 0x00000001,
  tdNestedPublic = 0x00000002,
  tdNestedPrivate = 0x00000003,
  tdSequentialLayout = 0x00000008,
  tdExplicitLayout = 0x00000010,
  tdInterface = 0x00000020,
  tdAbstract = 0x00000080,
  tdSealed = 0x00000100,
  tdSpecialName = 0x00000400,
  tdImport = 0x00001000,
  tdWindowsRuntime = 0x00004000,
};

/// Field Flags (CorFieldAttr, ECMA-335 II.23.1.5).
enum FieldAttributes : uint16_t {
  fdPrivate = 0x0001,
  fdPublic = 0x0006,
  fdStatic = 0x0010,
  fdInitOnly = 0x0020,
  fdLiteral = 0x0040,
  fdSpecialName = 0x0200,
  fdRTSpecialName = 0x0400,
  fdHasDefault = 0x8000,
};

/// MethodDef Flags (CorMethodAttr, ECMA-335 II.23.1.10).
enum MethodAttributes : uint16_t {
  mdPrivate = 0x0001,
  mdFamily = 0x0004,
  mdPublic = 0x0006,
  mdStatic = 0x0010,
  mdFinal = 0x0020,
  mdVirtual = 0x0040,
  mdHideBySig = 0x0080,
  mdNewSlot = 0x0100,
  mdAbstract = 0x0400,
  mdSpecialName = 0x0800,
  mdRTSpecialName = 0x1000,
};

/// MethodDef ImplFlags (CorMethodImpl, ECMA-335 II.23.1.11).
enum MethodImplAttributes : uint16_t {
  miIL = 0x0000,
  miNative = 0x0001,
  miRuntime = 0x0003,
};

/// Param Flags (CorParamAttr, ECMA-335 II.23.1.13).
enum ParamAttributes : uint16_t {
  pdIn = 0x0001,
  pdOut = 0x0002,
  pdOptional = 0x0010,
  pdHasDefault = 0x1000,
  pdHasFieldMarshal = 0x2000,
};

/// MethodSemantics Flags (ECMA-335 II.23.1.12).
enum MethodSemanticsAttributes : uint16_t {
  msSetter = 0x0001,
  msGetter = 0x0002,
  msOther = 0x0004,
  msAddOn = 0x0008,
  msRemoveOn = 0x0010,
  msFire = 0x0020,
};

/// Assembly / AssemblyRef Flags (ECMA-335 II.23.1.2).
enum AssemblyFlags : uint32_t {
  afPublicKey = 0x00000001,
  afContentType_Default = 0x00000000,
  afContentType_WindowsRuntime = 0x00000200,
};

/// ECMA-335 Signature Element Types (Partition II.23.1.16).
enum ElementType : uint8_t {
  ELEMENT_TYPE_END = 0x00,
  ELEMENT_TYPE_VOID = 0x01,
  ELEMENT_TYPE_BOOLEAN = 0x02,
  ELEMENT_TYPE_CHAR = 0x03,
  ELEMENT_TYPE_I1 = 0x04,
  ELEMENT_TYPE_U1 = 0x05,
  ELEMENT_TYPE_I2 = 0x06,
  ELEMENT_TYPE_U2 = 0x07,
  ELEMENT_TYPE_I4 = 0x08,
  ELEMENT_TYPE_U4 = 0x09,
  ELEMENT_TYPE_I8 = 0x0A,
  ELEMENT_TYPE_U8 = 0x0B,
  ELEMENT_TYPE_R4 = 0x0C,
  ELEMENT_TYPE_R8 = 0x0D,
  ELEMENT_TYPE_STRING = 0x0E,
  ELEMENT_TYPE_PTR = 0x0F,
  ELEMENT_TYPE_BYREF = 0x10,
  ELEMENT_TYPE_VALUETYPE = 0x11,
  ELEMENT_TYPE_CLASS = 0x12,
  ELEMENT_TYPE_VAR = 0x13,
  ELEMENT_TYPE_ARRAY = 0x14,
  ELEMENT_TYPE_GENERICINST = 0x15,
  ELEMENT_TYPE_TYPEDBYREF = 0x16,
  ELEMENT_TYPE_I = 0x18,
  ELEMENT_TYPE_U = 0x19,
  ELEMENT_TYPE_FNPTR = 0x1B,
  ELEMENT_TYPE_OBJECT = 0x1C,
  ELEMENT_TYPE_SZARRAY = 0x1D,
  ELEMENT_TYPE_MVAR = 0x1E,
  ELEMENT_TYPE_CMOD_REQD = 0x1F,
  ELEMENT_TYPE_CMOD_OPT = 0x20,
  ELEMENT_TYPE_PINNED = 0x45,
};

/// Signature calling convention flags (ECMA-335 II.23.2).
enum CallingConvention : uint8_t {
  IMAGE_CEE_CS_CALLCONV_DEFAULT = 0x00,
  IMAGE_CEE_CS_CALLCONV_FIELD = 0x06,
  IMAGE_CEE_CS_CALLCONV_LOCAL_SIG = 0x07,
  IMAGE_CEE_CS_CALLCONV_PROPERTY = 0x08,
  IMAGE_CEE_CS_CALLCONV_GENERICINST = 0x0A,
  IMAGE_CEE_CS_CALLCONV_GENERIC = 0x10,
  IMAGE_CEE_CS_CALLCONV_HASTHIS = 0x20,
  IMAGE_CEE_CS_CALLCONV_EXPLICITTHIS = 0x40,
};

//===----------------------------------------------------------------------===//
// Coded Index Helpers
//===----------------------------------------------------------------------===//

/// Encode a (TableId, 1-based RowIndex) pair into a coded index value.
/// Returns 0 if RowIndex is 0.
LLVM_ABI uint32_t encodeCodedIndex(CodedIndexKind Kind, TableId Table,
                                   uint32_t RowIndex);

/// Decode a coded index value into (TableId, 1-based RowIndex).
/// Returns (NumTables, 0) for 0 or invalid tag.
LLVM_ABI std::pair<TableId, uint32_t> decodeCodedIndex(CodedIndexKind Kind,
                                                       uint32_t Coded);

/// Encode/decode ECMA-335 compressed unsigned integers (Partition II.23.2).
LLVM_ABI void encodeCompressedUInt(uint32_t Val, SmallVectorImpl<uint8_t> &Out);
LLVM_ABI bool decodeCompressedUInt(ArrayRef<uint8_t> Data, size_t &Pos,
                                   uint32_t &Val);

/// Decode/encode ECMA-335 custom attribute SerString (Partition II.23.3).
/// Returns false on truncated/malformed input. Sets Out = std::nullopt when
/// the 0xFF null-string sentinel is encountered.
LLVM_ABI bool decodeSerString(ArrayRef<uint8_t> Blob, size_t &Pos,
                              std::optional<StringRef> &Out);
LLVM_ABI void encodeSerString(SmallVectorImpl<uint8_t> &Out, StringRef S);

//===----------------------------------------------------------------------===//
// ECMA-335 Metadata Table Row Structs
//===----------------------------------------------------------------------===//

struct ModuleRow {
  uint16_t Generation = 0;
  uint32_t Name = 0;
  uint32_t Mvid = 0;
  uint32_t EncId = 0;
  uint32_t EncBaseId = 0;
};

struct TypeRefRow {
  uint32_t ResolutionScope = 0; // Coded: ResolutionScope
  uint32_t TypeName = 0;
  uint32_t TypeNamespace = 0;
};

struct TypeDefRow {
  uint32_t Flags = 0;
  uint32_t TypeName = 0;
  uint32_t TypeNamespace = 0;
  uint32_t Extends = 0;    // Coded: TypeDefOrRef
  uint32_t FieldList = 1;  // 1-based index into Field
  uint32_t MethodList = 1; // 1-based index into MethodDef
};

struct FieldRow {
  uint16_t Flags = 0;
  uint32_t Name = 0;
  uint32_t Signature = 0;
};

struct MethodDefRow {
  uint32_t RVA = 0;
  uint16_t ImplFlags = 0;
  uint16_t Flags = 0;
  uint32_t Name = 0;
  uint32_t Signature = 0;
  uint32_t ParamList = 1; // 1-based index into Param
};

struct ParamRow {
  uint16_t Flags = 0;
  uint16_t Sequence = 0;
  uint32_t Name = 0;
};

struct InterfaceImplRow {
  uint32_t Class = 0;     // 1-based TypeDef
  uint32_t Interface = 0; // Coded: TypeDefOrRef
};

struct MemberRefRow {
  uint32_t Class = 0; // Coded: MemberRefParent
  uint32_t Name = 0;
  uint32_t Signature = 0;
};

struct ConstantRow {
  uint8_t Type = 0;
  uint32_t Parent = 0; // Coded: HasConstant
  uint32_t Value = 0;  // Blob index
};

struct CustomAttributeRow {
  uint32_t Parent = 0; // Coded: HasCustomAttribute
  uint32_t Type = 0;   // Coded: CustomAttributeType
  uint32_t Value = 0;  // Blob index
};

struct FieldMarshalRow {
  uint32_t Parent = 0;     // Coded: HasFieldMarshal
  uint32_t NativeType = 0; // Blob index
};

struct DeclSecurityRow {
  uint16_t Action = 0;
  uint32_t Parent = 0;        // Coded: HasDeclSecurity
  uint32_t PermissionSet = 0; // Blob index
};

struct ClassLayoutRow {
  uint16_t PackingSize = 0;
  uint32_t ClassSize = 0;
  uint32_t Parent = 0; // 1-based TypeDef
};

struct FieldLayoutRow {
  uint32_t Offset = 0;
  uint32_t Field = 0; // 1-based Field
};

struct StandAloneSigRow {
  uint32_t Signature = 0;
};

struct EventMapRow {
  uint32_t Parent = 0;    // 1-based TypeDef
  uint32_t EventList = 1; // 1-based Event
};

struct EventRow {
  uint16_t EventFlags = 0;
  uint32_t Name = 0;
  uint32_t EventType = 0; // Coded: TypeDefOrRef
};

struct PropertyMapRow {
  uint32_t Parent = 0;       // 1-based TypeDef
  uint32_t PropertyList = 1; // 1-based Property
};

struct PropertyRow {
  uint16_t Flags = 0;
  uint32_t Name = 0;
  uint32_t Type = 0; // Blob index
};

struct MethodSemanticsRow {
  uint16_t Semantics = 0;
  uint32_t Method = 0;      // 1-based MethodDef
  uint32_t Association = 0; // Coded: HasSemantics
};

struct MethodImplRow {
  uint32_t Class = 0;             // 1-based TypeDef
  uint32_t MethodBody = 0;        // Coded: MethodDefOrRef
  uint32_t MethodDeclaration = 0; // Coded: MethodDefOrRef
};

struct ModuleRefRow {
  uint32_t Name = 0;
};

struct TypeSpecRow {
  uint32_t Signature = 0;
};

struct ImplMapRow {
  uint16_t MappingFlags = 0;
  uint32_t MemberForwarded = 0; // Coded: MemberForwarded
  uint32_t ImportName = 0;
  uint32_t ImportScope = 0; // 1-based ModuleRef
};

struct FieldRVARow {
  uint32_t RVA = 0;
  uint32_t Field = 0; // 1-based Field
};

struct AssemblyRow {
  uint32_t HashAlgId = 0x8004; // SHA-1
  uint16_t MajorVersion = 255;
  uint16_t MinorVersion = 255;
  uint16_t BuildNumber = 255;
  uint16_t RevisionNumber = 255;
  uint32_t Flags = afContentType_WindowsRuntime;
  uint32_t PublicKey = 0;
  uint32_t Name = 0;
  uint32_t Culture = 0;
};

struct AssemblyRefRow {
  uint16_t MajorVersion = 255;
  uint16_t MinorVersion = 255;
  uint16_t BuildNumber = 255;
  uint16_t RevisionNumber = 255;
  uint32_t Flags = 0;
  uint32_t PublicKeyOrToken = 0;
  uint32_t Name = 0;
  uint32_t Culture = 0;
  uint32_t HashValue = 0;
};

struct FileRow {
  uint32_t Flags = 0;
  uint32_t Name = 0;
  uint32_t HashValue = 0;
};

struct ExportedTypeRow {
  uint32_t Flags = 0;
  uint32_t TypeDefId = 0;
  uint32_t TypeName = 0;
  uint32_t TypeNamespace = 0;
  uint32_t Implementation = 0; // Coded: Implementation
};

struct ManifestResourceRow {
  uint32_t Offset = 0;
  uint32_t Flags = 0;
  uint32_t Name = 0;
  uint32_t Implementation = 0; // Coded: Implementation
};

struct NestedClassRow {
  uint32_t NestedClass = 0;    // 1-based TypeDef
  uint32_t EnclosingClass = 0; // 1-based TypeDef
};

struct GenericParamRow {
  uint16_t Number = 0;
  uint16_t Flags = 0;
  uint32_t Owner = 0; // Coded: TypeOrMethodDef
  uint32_t Name = 0;
};

struct MethodSpecRow {
  uint32_t Method = 0;        // Coded: MethodDefOrRef
  uint32_t Instantiation = 0; // Blob index
};

struct GenericParamConstraintRow {
  uint32_t Owner = 0;      // 1-based GenericParam
  uint32_t Constraint = 0; // Coded: TypeDefOrRef
};

/// Container holding all parsed or constructed ECMA-335 metadata tables.
struct MetadataTables {
  std::vector<ModuleRow> Modules;
  std::vector<TypeRefRow> TypeRefs;
  std::vector<TypeDefRow> TypeDefs;
  std::vector<uint32_t> FieldPtrs; // Uncompressed #- indirection
  std::vector<FieldRow> Fields;
  std::vector<uint32_t> MethodPtrs; // Uncompressed #- indirection
  std::vector<MethodDefRow> MethodDefs;
  std::vector<uint32_t> ParamPtrs; // Uncompressed #- indirection
  std::vector<ParamRow> Params;
  std::vector<InterfaceImplRow> InterfaceImpls;
  std::vector<MemberRefRow> MemberRefs;
  std::vector<ConstantRow> Constants;
  std::vector<CustomAttributeRow> CustomAttributes;
  std::vector<FieldMarshalRow> FieldMarshals;
  std::vector<DeclSecurityRow> DeclSecurities;
  std::vector<ClassLayoutRow> ClassLayouts;
  std::vector<FieldLayoutRow> FieldLayouts;
  std::vector<StandAloneSigRow> StandAloneSigs;
  std::vector<EventMapRow> EventMaps;
  std::vector<uint32_t> EventPtrs;
  std::vector<EventRow> Events;
  std::vector<PropertyMapRow> PropertyMaps;
  std::vector<uint32_t> PropertyPtrs;
  std::vector<PropertyRow> Properties;
  std::vector<MethodSemanticsRow> MethodSemantics;
  std::vector<MethodImplRow> MethodImpls;
  std::vector<ModuleRefRow> ModuleRefs;
  std::vector<TypeSpecRow> TypeSpecs;
  std::vector<ImplMapRow> ImplMaps;
  std::vector<FieldRVARow> FieldRVAs;
  std::vector<AssemblyRow> Assemblies;
  std::vector<AssemblyRefRow> AssemblyRefs;
  std::vector<FileRow> Files;
  std::vector<ExportedTypeRow> ExportedTypes;
  std::vector<ManifestResourceRow> ManifestResources;
  std::vector<NestedClassRow> NestedClasses;
  std::vector<GenericParamRow> GenericParams;
  std::vector<MethodSpecRow> MethodSpecs;
  std::vector<GenericParamConstraintRow> GenericParamConstraints;

  LLVM_ABI uint32_t getRowCount(TableId Id) const;
};

//===----------------------------------------------------------------------===//
// Parsed WinMD Representation
//===----------------------------------------------------------------------===//

/// Parsed representation of an ECMA-335 metadata root (from .winmd or .cormeta).
struct WinMDFile {
  uint16_t MajorVersion = 1;
  uint16_t MinorVersion = 1;
  std::string VersionString;
  bool IsCompressed = true; // true for "#~", false for "#-"
  uint8_t HeapSizes = 0;
  uint64_t ValidMask = 0;
  uint64_t SortedMask = 0;

  // CLI header info if parsed from a PE32 .winmd container.
  bool HasPEContainer = false;
  uint16_t Machine = 0;
  uint32_t CorFlags = 0;
  uint32_t StrongNameSigRVA = 0;
  uint32_t StrongNameSigSize = 0;

  struct StreamInfo {
    std::string Name;
    uint32_t Offset = 0;
    uint32_t Size = 0;
  };
  SmallVector<StreamInfo, 8> Streams;

  std::vector<uint8_t> StringsHeap;
  std::vector<uint8_t> USHeap;
  std::vector<uint8_t> GuidHeap;
  std::vector<uint8_t> BlobHeap;

  MetadataTables Tables;

  /// Look up a NUL-terminated UTF-8 string in #Strings at byte offset.
  LLVM_ABI StringRef getString(uint32_t Offset) const;

  /// Look up a length-prefixed blob payload in #Blob at byte offset.
  LLVM_ABI ArrayRef<uint8_t> getBlob(uint32_t Offset) const;

  /// Look up a 16-byte GUID in #GUID by 1-based index.
  LLVM_ABI ArrayRef<uint8_t> getGuid(uint32_t Index1Based) const;

  /// Resolve pointer indirections for uncompressed #- streams.
  LLVM_ABI uint32_t resolveFieldIndex(uint32_t Raw1Based) const;
  LLVM_ABI uint32_t resolveMethodIndex(uint32_t Raw1Based) const;
  LLVM_ABI uint32_t resolveParamIndex(uint32_t Raw1Based) const;
  LLVM_ABI uint32_t resolveEventIndex(uint32_t Raw1Based) const;
  LLVM_ABI uint32_t resolvePropertyIndex(uint32_t Raw1Based) const;

  /// Half-open 1-based index ranges [Begin, End) for owned lists.
  LLVM_ABI std::pair<uint32_t, uint32_t>
  getFieldRange(uint32_t TypeDef1Based) const;
  LLVM_ABI std::pair<uint32_t, uint32_t>
  getMethodRange(uint32_t TypeDef1Based) const;
  LLVM_ABI std::pair<uint32_t, uint32_t>
  getParamRange(uint32_t MethodDef1Based) const;
  LLVM_ABI std::pair<uint32_t, uint32_t>
  getEventRange(uint32_t EventMap1Based) const;
  LLVM_ABI std::pair<uint32_t, uint32_t>
  getPropertyRange(uint32_t PropertyMap1Based) const;

  /// Resolve a TypeDefOrRef coded index to (Namespace, Name).
  /// Returns {"", ""} for TypeSpec or out-of-range indices.
  LLVM_ABI std::pair<StringRef, StringRef>
  resolveTypeDefOrRef(uint32_t Coded) const;

  struct CustomAttrTypeInfo {
    StringRef Namespace;
    StringRef Name;
    ArrayRef<uint8_t> SigBlob;
  };

  /// Resolve a CustomAttributeType coded index (MemberRef or MethodDef) to
  /// the attribute type's (Namespace, Name) and constructor signature blob.
  LLVM_ABI std::optional<CustomAttrTypeInfo>
  resolveCustomAttributeType(uint32_t TypeCoded) const;
};

/// Parse a raw ECMA-335 BSJB metadata buffer (e.g. from COFF .cormeta).
LLVM_ABI Expected<WinMDFile> parseMetadata(ArrayRef<uint8_t> Data);

/// Parse either a standalone PE32 .winmd file or a raw BSJB metadata buffer.
LLVM_ABI Expected<WinMDFile> parseWinMD(ArrayRef<uint8_t> Data);

//===----------------------------------------------------------------------===//
// ECMA-335 Strong-Name Key Parsing & RSA-SHA1 PE Signing
//===----------------------------------------------------------------------===//

/// Compute the 8-byte ECMA-335 PublicKeyToken (last 8 bytes of SHA1(Blob) in
/// reversed byte order, Partition II.6.3).
LLVM_ABI std::array<uint8_t, 8>
computePublicKeyToken(ArrayRef<uint8_t> PublicKeyBlob);

/// Parsed RSA strong-name key pair or public-key-only blob.
struct StrongNameKey {
  bool HasPrivateKey = false;
  uint32_t BitLen = 0;
  uint32_t PubExp = 0;
  /// Full ECMA-335 Assembly.PublicKey blob (12-byte ECMA header +
  /// CryptoAPI PUBLICKEYBLOB).
  std::vector<uint8_t> PublicKeyBlob;
  /// RSA components in little-endian byte order (matching CryptoAPI blobs).
  std::vector<uint8_t> Modulus; // N = BitLen / 8
  std::vector<uint8_t> Prime1;  // H = BitLen / 16
  std::vector<uint8_t> Prime2;  // H
  std::vector<uint8_t> Exp1;    // H
  std::vector<uint8_t> Exp2;    // H
  std::vector<uint8_t> Coeff;   // H
  std::vector<uint8_t> PrivExp; // N
};

/// Parse a strong-name key file: CryptoAPI PRIVATEKEYBLOB (.snk), ECMA-335
/// PublicKeyBlob (sn -p), or raw CryptoAPI PUBLICKEYBLOB.
LLVM_ABI Expected<StrongNameKey> parseStrongNameKey(ArrayRef<uint8_t> Data);

/// Compute and write the ECMA-335 II.25.3.3.2 RSA-SHA1 strong-name signature
/// and PE CheckSum into a PE32/PE32+ .winmd image in place.
LLVM_ABI Error signWinMDPE(MutableArrayRef<uint8_t> PEData,
                           const StrongNameKey &Key);

/// Verify the ECMA-335 II.25.3.3.2 RSA-SHA1 strong-name signature of a signed
/// PE32/PE32+ .winmd image against its embedded Assembly.PublicKey blob.
LLVM_ABI Error verifyWinMDPE(ArrayRef<uint8_t> PEData);

//===----------------------------------------------------------------------===//
// WinMD Builder & PE32 Writer
//===----------------------------------------------------------------------===//

struct WriteOptions {
  std::string VersionString = "WindowsRuntime 1.4";
  bool DelaySign = false;
  uint32_t StrongNameSigSize = 0; // e.g. 128 bytes when strong-name/delay-sign
  uint32_t Timestamp = 0;
  bool EmitUncompressed = false; // false -> "#~" (standard), true -> "#-"
};

class WinMDBuilder {
public:
  LLVM_ABI WinMDBuilder();

  // Heap builders (deduplicated).
  LLVM_ABI uint32_t addString(StringRef S);
  LLVM_ABI uint32_t addBlob(ArrayRef<uint8_t> Data);
  LLVM_ABI uint32_t addGuid(ArrayRef<uint8_t> Guid16);
  LLVM_ABI uint32_t addUserString(StringRef UTF8);

  // Table row builders (return 1-based row indices).
  LLVM_ABI uint32_t setModule(StringRef Name, ArrayRef<uint8_t> Mvid = {});
  LLVM_ABI uint32_t setAssembly(StringRef Name, uint16_t Major = 255,
                                uint16_t Minor = 255, uint16_t Build = 255,
                                uint16_t Rev = 255,
                                uint32_t Flags = afContentType_WindowsRuntime,
                                ArrayRef<uint8_t> PublicKey = {},
                                uint32_t HashAlgId = 0x8004,
                                StringRef Culture = "");

  LLVM_ABI uint32_t addAssemblyRef(StringRef Name, uint16_t Major = 255,
                                   uint16_t Minor = 255, uint16_t Build = 255,
                                   uint16_t Rev = 255, uint32_t Flags = 0,
                                   ArrayRef<uint8_t> PublicKeyOrToken = {},
                                   StringRef Culture = "",
                                   ArrayRef<uint8_t> HashValue = {});

  LLVM_ABI uint32_t addModuleRef(StringRef Name);
  LLVM_ABI uint32_t addTypeRef(uint32_t ResolutionScope, StringRef Namespace,
                               StringRef Name);
  LLVM_ABI uint32_t addTypeDef(uint32_t Flags, StringRef Namespace,
                               StringRef Name, uint32_t Extends);
  LLVM_ABI uint32_t addField(uint16_t Flags, StringRef Name,
                             ArrayRef<uint8_t> SigBlob);
  LLVM_ABI uint32_t addMethodDef(uint32_t RVA, uint16_t ImplFlags,
                                 uint16_t Flags, StringRef Name,
                                 ArrayRef<uint8_t> SigBlob);
  LLVM_ABI uint32_t addParam(uint16_t Flags, uint16_t Sequence, StringRef Name);
  LLVM_ABI uint32_t addInterfaceImpl(uint32_t ClassTypeDef,
                                     uint32_t InterfaceCodedIdx);
  LLVM_ABI uint32_t addMemberRef(uint32_t ClassCodedIdx, StringRef Name,
                                 ArrayRef<uint8_t> SigBlob);
  LLVM_ABI uint32_t addConstant(uint8_t Type, uint32_t ParentCodedIdx,
                                ArrayRef<uint8_t> ValueBlob);
  LLVM_ABI uint32_t addCustomAttribute(uint32_t ParentCodedIdx,
                                       uint32_t TypeCodedIdx,
                                       ArrayRef<uint8_t> ValueBlob);
  LLVM_ABI uint32_t addFieldMarshal(uint32_t ParentCodedIdx,
                                    ArrayRef<uint8_t> NativeTypeBlob);
  LLVM_ABI uint32_t addDeclSecurity(uint16_t Action, uint32_t ParentCodedIdx,
                                    ArrayRef<uint8_t> PermBlob);
  LLVM_ABI uint32_t addClassLayout(uint16_t PackingSize, uint32_t ClassSize,
                                   uint32_t ParentTypeDef);
  LLVM_ABI uint32_t addFieldLayout(uint32_t Offset, uint32_t FieldIdx);
  LLVM_ABI uint32_t addStandAloneSig(ArrayRef<uint8_t> SigBlob);
  LLVM_ABI uint32_t addEventMap(uint32_t ParentTypeDef, uint32_t EventList);
  LLVM_ABI uint32_t addEvent(uint16_t EventFlags, StringRef Name,
                             uint32_t EventTypeCodedIdx);
  LLVM_ABI uint32_t addPropertyMap(uint32_t ParentTypeDef,
                                   uint32_t PropertyList);
  LLVM_ABI uint32_t addProperty(uint16_t Flags, StringRef Name,
                                ArrayRef<uint8_t> TypeSigBlob);
  LLVM_ABI uint32_t addMethodSemantics(uint16_t Semantics,
                                       uint32_t MethodDefIdx,
                                       uint32_t AssocCodedIdx);
  LLVM_ABI uint32_t addMethodImpl(uint32_t ClassTypeDef,
                                  uint32_t BodyCodedIdx,
                                  uint32_t DeclCodedIdx);
  LLVM_ABI uint32_t addTypeSpec(ArrayRef<uint8_t> SigBlob);
  LLVM_ABI uint32_t addImplMap(uint16_t MappingFlags,
                               uint32_t MemberForwardedCodedIdx,
                               StringRef ImportName, uint32_t ModuleRefIdx);
  LLVM_ABI uint32_t addFieldRVA(uint32_t RVA, uint32_t FieldIdx);
  LLVM_ABI uint32_t addNestedClass(uint32_t NestedTypeDef,
                                   uint32_t EnclosingTypeDef);
  LLVM_ABI uint32_t addGenericParam(uint16_t Number, uint16_t Flags,
                                    uint32_t OwnerCodedIdx, StringRef Name);
  LLVM_ABI uint32_t addMethodSpec(uint32_t MethodCodedIdx,
                                  ArrayRef<uint8_t> InstBlob);
  LLVM_ABI uint32_t addGenericParamConstraint(uint32_t OwnerGPIdx,
                                              uint32_t ConstraintCodedIdx);

  MetadataTables &getTables() { return Tables; }
  const MetadataTables &getTables() const { return Tables; }

  /// Serialize BSJB metadata root + streams (#~ or #-, #Strings, #US, #GUID,
  /// #Blob).
  LLVM_ABI std::vector<uint8_t>
  serializeMetadata(const WriteOptions &Opts = {}) const;

  /// Wrap BSJB metadata into a canonical architecture-neutral PE32 .winmd DLL.
  LLVM_ABI std::vector<uint8_t>
  serializePE(const WriteOptions &Opts = {}) const;

private:
  std::vector<uint8_t> StringsHeap;
  std::vector<uint8_t> USHeap;
  std::vector<uint8_t> GuidHeap;
  std::vector<uint8_t> BlobHeap;

  StringMap<uint32_t> StringCache;
  StringMap<uint32_t> BlobCache;
  StringMap<uint32_t> GuidCache;
  DenseMap<uint32_t, uint32_t> ModuleRefCache;
  DenseMap<uint32_t, uint32_t> TypeSpecCache;
  DenseMap<std::pair<uint32_t, uint32_t>, uint32_t> InterfaceImplCache;
  DenseMap<std::tuple<uint32_t, uint32_t, uint32_t>, uint32_t> TypeRefCache;
  DenseMap<std::tuple<uint32_t, uint32_t, uint32_t>, uint32_t> MemberRefCache;
  DenseMap<std::tuple<uint32_t, uint32_t, uint32_t>, uint32_t>
      CustomAttributeCache;

  MetadataTables Tables;
};

//===----------------------------------------------------------------------===//
// WinMD / .cormeta Merger (for lld-link /WINMD and mdmerge)
//===----------------------------------------------------------------------===//

struct MergeOptions {
  std::string AssemblyName;
  uint16_t MajorVersion = 255;
  uint16_t MinorVersion = 255;
  uint16_t BuildNumber = 255;
  uint16_t RevisionNumber = 255;
  uint32_t AssemblyFlags = afContentType_WindowsRuntime;
  std::vector<uint8_t> PublicKey;
  WriteOptions WriteOpts;

  /// If true, fail when two input files define the same (Namespace, Name) type.
  bool RejectDuplicateTypes = false;
  /// If true, strip types annotated with InternalAttribute (and their
  /// exclusiveto interfaces).
  bool RemoveInternal = false;
  /// If true, keep only types annotated with InternalAttribute (and their
  /// exclusiveto interfaces), stripping all non-internal types.
  bool KeepOnlyInternal = false;
  /// If non-empty, only emit TypeDefs whose namespace equals NamespaceFilter or
  /// starts with "<NamespaceFilter>.". TypeDefs in other namespaces are emitted
  /// as external TypeRefs targeting ExternalPartitions.
  std::string NamespaceFilter;
  /// Map from namespace -> target partition AssemblyRef name when partitioning
  /// merged metadata across multiple output .winmd files (-n <depth>).
  StringMap<std::string> ExternalPartitions;
};

/// Merge one or more pre-parsed WinMDFile inputs into a single canonical
/// WindowsRuntime 1.4 PE32 .winmd file.
LLVM_ABI Expected<std::vector<uint8_t>>
mergeWinMD(ArrayRef<const WinMDFile *> Inputs, const MergeOptions &Opts);

/// Merge one or more .cormeta (uncompressed #- or compressed #~) or .winmd
/// buffers into a single canonical WindowsRuntime 1.4 PE32 .winmd file.
LLVM_ABI Expected<std::vector<uint8_t>>
mergeWinMD(ArrayRef<ArrayRef<uint8_t>> MetadataBlobs,
           const MergeOptions &Opts);

/// Unresolved external TypeRef reported by validateWinMDReferences.
struct ValidationError {
  std::string Namespace;
  std::string Name;
  std::string Scope;
};

/// Validate that external TypeRefs in `File` resolve against `File`'s own
/// TypeDefs or against `ExternalRefs` (loaded from -metadata_dir / peer
/// outputs). When `Partial` is true, TypeRefs whose target namespace is not
/// covered by any loaded metadata assembly are permitted, while TypeRefs
/// targeting a loaded namespace must resolve.
LLVM_ABI std::vector<ValidationError>
validateWinMDReferences(const WinMDFile &File,
                        ArrayRef<const WinMDFile *> ExternalRefs,
                        bool Partial = false);

} // namespace winmd
} // namespace object
} // namespace llvm

#endif // LLVM_OBJECT_WINMD_H
