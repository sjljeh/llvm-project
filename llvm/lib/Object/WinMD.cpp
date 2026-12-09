//===- WinMD.cpp - ECMA-335 Windows Metadata (.winmd) library -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Object/WinMD.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/SHA1.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <map>
#include <set>
#include <tuple>

using namespace llvm;
using namespace llvm::object::winmd;
using namespace llvm::support::endian;

namespace {

struct CodedIndexSpec {
  uint8_t TagBits;
  uint8_t NumTables;
  TableId Tables[24];
};

static const CodedIndexSpec &getCodedIndexSpec(CodedIndexKind Kind) {
  static constexpr CodedIndexSpec Specs[] = {
      // TypeDefOrRef
      {2, 3, {TableId::TypeDef, TableId::TypeRef, TableId::TypeSpec}},
      // HasConstant
      {2, 3, {TableId::Field, TableId::Param, TableId::Property}},
      // HasCustomAttribute
      {5,
       22,
       {TableId::MethodDef,
        TableId::Field,
        TableId::TypeRef,
        TableId::TypeDef,
        TableId::Param,
        TableId::InterfaceImpl,
        TableId::MemberRef,
        TableId::Module,
        TableId::DeclSecurity,
        TableId::Property,
        TableId::Event,
        TableId::StandAloneSig,
        TableId::ModuleRef,
        TableId::TypeSpec,
        TableId::Assembly,
        TableId::AssemblyRef,
        TableId::File,
        TableId::ExportedType,
        TableId::ManifestResource,
        TableId::GenericParam,
        TableId::GenericParamConstraint,
        TableId::MethodSpec}},
      // HasFieldMarshal
      {1, 2, {TableId::Field, TableId::Param}},
      // HasDeclSecurity
      {2, 3, {TableId::TypeDef, TableId::MethodDef, TableId::Assembly}},
      // MemberRefParent
      {3,
       5,
       {TableId::TypeDef, TableId::TypeRef, TableId::ModuleRef,
        TableId::MethodDef, TableId::TypeSpec}},
      // HasSemantics
      {1, 2, {TableId::Event, TableId::Property}},
      // MethodDefOrRef
      {1, 2, {TableId::MethodDef, TableId::MemberRef}},
      // MemberForwarded
      {1, 2, {TableId::Field, TableId::MethodDef}},
      // Implementation
      {2, 3, {TableId::File, TableId::AssemblyRef, TableId::ExportedType}},
      // CustomAttributeType
      {3,
       5,
       {TableId::NumTables, TableId::NumTables, TableId::MethodDef,
        TableId::MemberRef, TableId::NumTables}},
      // ResolutionScope
      {2,
       4,
       {TableId::Module, TableId::ModuleRef, TableId::AssemblyRef,
        TableId::TypeRef}},
      // TypeOrMethodDef
      {1, 2, {TableId::TypeDef, TableId::MethodDef}},
  };
  return Specs[static_cast<size_t>(Kind)];
}

static bool isCodedIndexWide(CodedIndexKind Kind,
                             const uint32_t RowCounts[TableId::NumTables]) {
  const CodedIndexSpec &Spec = getCodedIndexSpec(Kind);
  uint32_t MaxRows = 0;
  for (uint8_t I = 0; I < Spec.NumTables; ++I) {
    if (Spec.Tables[I] < TableId::NumTables)
      MaxRows = std::max(MaxRows, RowCounts[Spec.Tables[I]]);
  }
  return MaxRows >= (1u << (16 - Spec.TagBits));
}

static void appendU8(std::vector<uint8_t> &Out, uint8_t V) { Out.push_back(V); }

static void appendU16(std::vector<uint8_t> &Out, uint16_t V) {
  uint8_t Buf[2];
  write16le(Buf, V);
  Out.insert(Out.end(), Buf, Buf + 2);
}

static void appendU32(std::vector<uint8_t> &Out, uint32_t V) {
  uint8_t Buf[4];
  write32le(Buf, V);
  Out.insert(Out.end(), Buf, Buf + 4);
}

static void appendU64(std::vector<uint8_t> &Out, uint64_t V) {
  uint8_t Buf[8];
  write64le(Buf, V);
  Out.insert(Out.end(), Buf, Buf + 8);
}

static void appendIndex(std::vector<uint8_t> &Out, uint32_t V, bool Wide) {
  if (Wide)
    appendU32(Out, V);
  else
    appendU16(Out, static_cast<uint16_t>(V));
}

static void padTo4(std::vector<uint8_t> &Out) {
  while (Out.size() % 4 != 0)
    Out.push_back(0);
}

static Error makeWinMDError(const Twine &Msg) {
  return createStringError(inconvertibleErrorCode(), "WinMD: " + Msg);
}

struct ByteReader {
  ArrayRef<uint8_t> Data;
  size_t Pos = 0;

  explicit ByteReader(ArrayRef<uint8_t> D, size_t Start = 0)
      : Data(D), Pos(Start) {}

  bool has(size_t N) const { return Pos <= Data.size() && N <= Data.size() - Pos; }

  Expected<uint8_t> readU8() {
    if (!has(1))
      return makeWinMDError("unexpected end of metadata reading uint8");
    return Data[Pos++];
  }

  Expected<uint16_t> readU16() {
    if (!has(2))
      return makeWinMDError("unexpected end of metadata reading uint16");
    uint16_t V = read16le(Data.data() + Pos);
    Pos += 2;
    return V;
  }

  Expected<uint32_t> readU32() {
    if (!has(4))
      return makeWinMDError("unexpected end of metadata reading uint32");
    uint32_t V = read32le(Data.data() + Pos);
    Pos += 4;
    return V;
  }

  Expected<uint64_t> readU64() {
    if (!has(8))
      return makeWinMDError("unexpected end of metadata reading uint64");
    uint64_t V = read64le(Data.data() + Pos);
    Pos += 8;
    return V;
  }

  Expected<uint32_t> readIndex(bool Wide) {
    if (Wide)
      return readU32();
    auto V = readU16();
    if (!V)
      return V.takeError();
    return static_cast<uint32_t>(*V);
  }
};

static std::array<uint8_t, 16> computeDeterministicGuid(StringRef Seed) {
  auto Hash = SHA1::hash(arrayRefFromStringRef(Seed));
  std::array<uint8_t, 16> Guid;
  std::memcpy(Guid.data(), Hash.data(), 16);
  // Set RFC 4122 version 5 and variant bits in Microsoft mixed-endian GUID
  // representation (Data3 high nibble, Data4[0] top 2 bits).
  Guid[7] = static_cast<uint8_t>((Guid[7] & 0x0F) | 0x50);
  Guid[8] = static_cast<uint8_t>((Guid[8] & 0x3F) | 0x80);
  return Guid;
}

} // namespace

//===----------------------------------------------------------------------===//
// Coded Index & Compressed Integer Helpers
//===----------------------------------------------------------------------===//

uint32_t llvm::object::winmd::encodeCodedIndex(CodedIndexKind Kind,
                                               TableId Table,
                                               uint32_t RowIndex) {
  if (RowIndex == 0)
    return 0;
  const CodedIndexSpec &Spec = getCodedIndexSpec(Kind);
  for (uint8_t Tag = 0; Tag < Spec.NumTables; ++Tag) {
    if (Spec.Tables[Tag] == Table)
      return (RowIndex << Spec.TagBits) | Tag;
  }
  return 0;
}

std::pair<TableId, uint32_t>
llvm::object::winmd::decodeCodedIndex(CodedIndexKind Kind, uint32_t Coded) {
  if (Coded == 0)
    return {TableId::NumTables, 0};
  const CodedIndexSpec &Spec = getCodedIndexSpec(Kind);
  uint32_t Tag = Coded & ((1u << Spec.TagBits) - 1u);
  uint32_t Row = Coded >> Spec.TagBits;
  if (Tag >= Spec.NumTables || Spec.Tables[Tag] == TableId::NumTables)
    return {TableId::NumTables, 0};
  return {Spec.Tables[Tag], Row};
}

void llvm::object::winmd::encodeCompressedUInt(uint32_t Val,
                                               SmallVectorImpl<uint8_t> &Out) {
  if (Val <= 0x7Fu) {
    Out.push_back(static_cast<uint8_t>(Val));
  } else if (Val <= 0x3FFFu) {
    Out.push_back(static_cast<uint8_t>((Val >> 8) | 0x80u));
    Out.push_back(static_cast<uint8_t>(Val & 0xFFu));
  } else {
    Out.push_back(static_cast<uint8_t>(((Val >> 24) & 0x1Fu) | 0xC0u));
    Out.push_back(static_cast<uint8_t>((Val >> 16) & 0xFFu));
    Out.push_back(static_cast<uint8_t>((Val >> 8) & 0xFFu));
    Out.push_back(static_cast<uint8_t>(Val & 0xFFu));
  }
}

bool llvm::object::winmd::decodeCompressedUInt(ArrayRef<uint8_t> Data,
                                               size_t &Pos, uint32_t &Val) {
  if (Pos >= Data.size())
    return false;
  uint8_t B0 = Data[Pos];
  if ((B0 & 0x80u) == 0) {
    Val = B0;
    Pos += 1;
    return true;
  }
  if ((B0 & 0xC0u) == 0x80u) {
    if (Pos + 2 > Data.size())
      return false;
    Val = ((static_cast<uint32_t>(B0 & 0x3Fu)) << 8) | Data[Pos + 1];
    Pos += 2;
    return true;
  }
  if ((B0 & 0xE0u) == 0xC0u) {
    if (Pos + 4 > Data.size())
      return false;
    Val = ((static_cast<uint32_t>(B0 & 0x1Fu)) << 24) |
          (static_cast<uint32_t>(Data[Pos + 1]) << 16) |
          (static_cast<uint32_t>(Data[Pos + 2]) << 8) | Data[Pos + 3];
    Pos += 4;
    return true;
  }
  return false;
}

//===----------------------------------------------------------------------===//
// MetadataTables & WinMDFile Helpers
//===----------------------------------------------------------------------===//

uint32_t MetadataTables::getRowCount(TableId Id) const {
  switch (Id) {
  case TableId::Module:
    return static_cast<uint32_t>(Modules.size());
  case TableId::TypeRef:
    return static_cast<uint32_t>(TypeRefs.size());
  case TableId::TypeDef:
    return static_cast<uint32_t>(TypeDefs.size());
  case TableId::FieldPtr:
    return static_cast<uint32_t>(FieldPtrs.size());
  case TableId::Field:
    return static_cast<uint32_t>(Fields.size());
  case TableId::MethodPtr:
    return static_cast<uint32_t>(MethodPtrs.size());
  case TableId::MethodDef:
    return static_cast<uint32_t>(MethodDefs.size());
  case TableId::ParamPtr:
    return static_cast<uint32_t>(ParamPtrs.size());
  case TableId::Param:
    return static_cast<uint32_t>(Params.size());
  case TableId::InterfaceImpl:
    return static_cast<uint32_t>(InterfaceImpls.size());
  case TableId::MemberRef:
    return static_cast<uint32_t>(MemberRefs.size());
  case TableId::Constant:
    return static_cast<uint32_t>(Constants.size());
  case TableId::CustomAttribute:
    return static_cast<uint32_t>(CustomAttributes.size());
  case TableId::FieldMarshal:
    return static_cast<uint32_t>(FieldMarshals.size());
  case TableId::DeclSecurity:
    return static_cast<uint32_t>(DeclSecurities.size());
  case TableId::ClassLayout:
    return static_cast<uint32_t>(ClassLayouts.size());
  case TableId::FieldLayout:
    return static_cast<uint32_t>(FieldLayouts.size());
  case TableId::StandAloneSig:
    return static_cast<uint32_t>(StandAloneSigs.size());
  case TableId::EventMap:
    return static_cast<uint32_t>(EventMaps.size());
  case TableId::EventPtr:
    return static_cast<uint32_t>(EventPtrs.size());
  case TableId::Event:
    return static_cast<uint32_t>(Events.size());
  case TableId::PropertyMap:
    return static_cast<uint32_t>(PropertyMaps.size());
  case TableId::PropertyPtr:
    return static_cast<uint32_t>(PropertyPtrs.size());
  case TableId::Property:
    return static_cast<uint32_t>(Properties.size());
  case TableId::MethodSemantics:
    return static_cast<uint32_t>(MethodSemantics.size());
  case TableId::MethodImpl:
    return static_cast<uint32_t>(MethodImpls.size());
  case TableId::ModuleRef:
    return static_cast<uint32_t>(ModuleRefs.size());
  case TableId::TypeSpec:
    return static_cast<uint32_t>(TypeSpecs.size());
  case TableId::ImplMap:
    return static_cast<uint32_t>(ImplMaps.size());
  case TableId::FieldRVA:
    return static_cast<uint32_t>(FieldRVAs.size());
  case TableId::Assembly:
    return static_cast<uint32_t>(Assemblies.size());
  case TableId::AssemblyRef:
    return static_cast<uint32_t>(AssemblyRefs.size());
  case TableId::File:
    return static_cast<uint32_t>(Files.size());
  case TableId::ExportedType:
    return static_cast<uint32_t>(ExportedTypes.size());
  case TableId::ManifestResource:
    return static_cast<uint32_t>(ManifestResources.size());
  case TableId::NestedClass:
    return static_cast<uint32_t>(NestedClasses.size());
  case TableId::GenericParam:
    return static_cast<uint32_t>(GenericParams.size());
  case TableId::MethodSpec:
    return static_cast<uint32_t>(MethodSpecs.size());
  case TableId::GenericParamConstraint:
    return static_cast<uint32_t>(GenericParamConstraints.size());
  default:
    return 0;
  }
}

StringRef WinMDFile::getString(uint32_t Offset) const {
  if (Offset >= StringsHeap.size())
    return "";
  size_t End = Offset;
  while (End < StringsHeap.size() && StringsHeap[End] != 0)
    ++End;
  return StringRef(reinterpret_cast<const char *>(StringsHeap.data() + Offset),
                   End - Offset);
}

ArrayRef<uint8_t> WinMDFile::getBlob(uint32_t Offset) const {
  if (Offset >= BlobHeap.size())
    return {};
  size_t Pos = Offset;
  uint32_t Len = 0;
  if (!decodeCompressedUInt(BlobHeap, Pos, Len))
    return {};
  if (Pos + Len > BlobHeap.size())
    return {};
  return ArrayRef<uint8_t>(BlobHeap.data() + Pos, Len);
}

ArrayRef<uint8_t> WinMDFile::getGuid(uint32_t Index1Based) const {
  if (Index1Based == 0)
    return {};
  size_t Off = static_cast<size_t>(Index1Based - 1) * 16;
  if (Off + 16 > GuidHeap.size())
    return {};
  return ArrayRef<uint8_t>(GuidHeap.data() + Off, 16);
}

uint32_t WinMDFile::resolveFieldIndex(uint32_t Raw1Based) const {
  if (!Tables.FieldPtrs.empty() && Raw1Based >= 1 &&
      Raw1Based <= Tables.FieldPtrs.size())
    return Tables.FieldPtrs[Raw1Based - 1];
  return Raw1Based;
}

uint32_t WinMDFile::resolveMethodIndex(uint32_t Raw1Based) const {
  if (!Tables.MethodPtrs.empty() && Raw1Based >= 1 &&
      Raw1Based <= Tables.MethodPtrs.size())
    return Tables.MethodPtrs[Raw1Based - 1];
  return Raw1Based;
}

uint32_t WinMDFile::resolveParamIndex(uint32_t Raw1Based) const {
  if (!Tables.ParamPtrs.empty() && Raw1Based >= 1 &&
      Raw1Based <= Tables.ParamPtrs.size())
    return Tables.ParamPtrs[Raw1Based - 1];
  return Raw1Based;
}

uint32_t WinMDFile::resolveEventIndex(uint32_t Raw1Based) const {
  if (!Tables.EventPtrs.empty() && Raw1Based >= 1 &&
      Raw1Based <= Tables.EventPtrs.size())
    return Tables.EventPtrs[Raw1Based - 1];
  return Raw1Based;
}

uint32_t WinMDFile::resolvePropertyIndex(uint32_t Raw1Based) const {
  if (!Tables.PropertyPtrs.empty() && Raw1Based >= 1 &&
      Raw1Based <= Tables.PropertyPtrs.size())
    return Tables.PropertyPtrs[Raw1Based - 1];
  return Raw1Based;
}

std::pair<uint32_t, uint32_t>
WinMDFile::getFieldRange(uint32_t TypeDef1Based) const {
  if (TypeDef1Based == 0 || TypeDef1Based > Tables.TypeDefs.size())
    return {1, 1};
  uint32_t Total = static_cast<uint32_t>(
      Tables.FieldPtrs.empty() ? Tables.Fields.size() : Tables.FieldPtrs.size());
  uint32_t Begin = Tables.TypeDefs[TypeDef1Based - 1].FieldList;
  uint32_t End = (TypeDef1Based < Tables.TypeDefs.size())
                     ? Tables.TypeDefs[TypeDef1Based].FieldList
                     : Total + 1;
  Begin = std::min(Begin, Total + 1);
  End = std::min(End, Total + 1);
  if (End < Begin)
    End = Begin;
  return {Begin, End};
}

std::pair<uint32_t, uint32_t>
WinMDFile::getMethodRange(uint32_t TypeDef1Based) const {
  if (TypeDef1Based == 0 || TypeDef1Based > Tables.TypeDefs.size())
    return {1, 1};
  uint32_t Total = static_cast<uint32_t>(Tables.MethodPtrs.empty()
                                             ? Tables.MethodDefs.size()
                                             : Tables.MethodPtrs.size());
  uint32_t Begin = Tables.TypeDefs[TypeDef1Based - 1].MethodList;
  uint32_t End = (TypeDef1Based < Tables.TypeDefs.size())
                     ? Tables.TypeDefs[TypeDef1Based].MethodList
                     : Total + 1;
  Begin = std::min(Begin, Total + 1);
  End = std::min(End, Total + 1);
  if (End < Begin)
    End = Begin;
  return {Begin, End};
}

std::pair<uint32_t, uint32_t>
WinMDFile::getParamRange(uint32_t MethodDef1Based) const {
  if (MethodDef1Based == 0 || MethodDef1Based > Tables.MethodDefs.size())
    return {1, 1};
  uint32_t Total = static_cast<uint32_t>(
      Tables.ParamPtrs.empty() ? Tables.Params.size() : Tables.ParamPtrs.size());
  uint32_t Begin = Tables.MethodDefs[MethodDef1Based - 1].ParamList;
  uint32_t End = (MethodDef1Based < Tables.MethodDefs.size())
                     ? Tables.MethodDefs[MethodDef1Based].ParamList
                     : Total + 1;
  Begin = std::min(Begin, Total + 1);
  End = std::min(End, Total + 1);
  if (End < Begin)
    End = Begin;
  return {Begin, End};
}

std::pair<uint32_t, uint32_t>
WinMDFile::getEventRange(uint32_t EventMap1Based) const {
  if (EventMap1Based == 0 || EventMap1Based > Tables.EventMaps.size())
    return {1, 1};
  uint32_t Total = static_cast<uint32_t>(
      Tables.EventPtrs.empty() ? Tables.Events.size() : Tables.EventPtrs.size());
  uint32_t Begin = Tables.EventMaps[EventMap1Based - 1].EventList;
  uint32_t End = (EventMap1Based < Tables.EventMaps.size())
                     ? Tables.EventMaps[EventMap1Based].EventList
                     : Total + 1;
  Begin = std::min(Begin, Total + 1);
  End = std::min(End, Total + 1);
  if (End < Begin)
    End = Begin;
  return {Begin, End};
}

std::pair<uint32_t, uint32_t>
WinMDFile::getPropertyRange(uint32_t PropertyMap1Based) const {
  if (PropertyMap1Based == 0 || PropertyMap1Based > Tables.PropertyMaps.size())
    return {1, 1};
  uint32_t Total = static_cast<uint32_t>(Tables.PropertyPtrs.empty()
                                             ? Tables.Properties.size()
                                             : Tables.PropertyPtrs.size());
  uint32_t Begin = Tables.PropertyMaps[PropertyMap1Based - 1].PropertyList;
  uint32_t End = (PropertyMap1Based < Tables.PropertyMaps.size())
                     ? Tables.PropertyMaps[PropertyMap1Based].PropertyList
                     : Total + 1;
  Begin = std::min(Begin, Total + 1);
  End = std::min(End, Total + 1);
  if (End < Begin)
    End = Begin;
  return {Begin, End};
}

//===----------------------------------------------------------------------===//
// ECMA-335 Metadata Reader
//===----------------------------------------------------------------------===//

static Error parseTableStream(ArrayRef<uint8_t> Stream, WinMDFile &Out) {
  ByteReader R(Stream);
  auto Reserved0 = R.readU32();
  if (!Reserved0)
    return Reserved0.takeError();
  auto Maj = R.readU8();
  auto Min = R.readU8();
  auto HeapSizes = R.readU8();
  auto Reserved1 = R.readU8();
  auto Valid = R.readU64();
  auto Sorted = R.readU64();
  if (!Maj || !Min || !HeapSizes || !Reserved1 || !Valid || !Sorted)
    return makeWinMDError("truncated #~/#- table stream header");

  Out.HeapSizes = *HeapSizes;
  Out.ValidMask = *Valid;
  Out.SortedMask = *Sorted;

  uint32_t RowCounts[TableId::NumTables] = {};
  for (uint8_t T = 0; T < 64; ++T) {
    if ((*Valid >> T) & 1ULL) {
      auto Cnt = R.readU32();
      if (!Cnt)
        return Cnt.takeError();
      if (T < TableId::NumTables)
        RowCounts[T] = *Cnt;
    }
  }

  // Uncompressed #- streams emitted by MSVC /ZW may set bit 0x40 in HeapSizes
  // to signal a 4-byte extra data word immediately after the row counts.
  if (Out.HeapSizes & 0x40u) {
    auto Extra = R.readU32();
    if (!Extra)
      return Extra.takeError();
  }

  bool StrWide = (Out.HeapSizes & 0x01u) != 0;
  bool GuidWide = (Out.HeapSizes & 0x02u) != 0;
  bool BlobWide = (Out.HeapSizes & 0x04u) != 0;

  auto tableWide = [&](TableId T) { return RowCounts[T] >= 65536u; };
  auto listTableWide = [&](TableId Direct, TableId Ptr) {
    uint32_t Cnt = RowCounts[Ptr] ? RowCounts[Ptr] : RowCounts[Direct];
    return Cnt >= 65536u;
  };
  auto codedWide = [&](CodedIndexKind K) {
    return isCodedIndexWide(K, RowCounts);
  };

  auto readStr = [&]() { return R.readIndex(StrWide); };
  auto readGuid = [&]() { return R.readIndex(GuidWide); };
  auto readBlob = [&]() { return R.readIndex(BlobWide); };
  auto readTbl = [&](TableId T) { return R.readIndex(tableWide(T)); };
  auto readListTbl = [&](TableId Direct, TableId Ptr) {
    return R.readIndex(listTableWide(Direct, Ptr));
  };
  auto readCI = [&](CodedIndexKind K) { return R.readIndex(codedWide(K)); };

#define CHECK_READ(Var, Expr)                                                  \
  auto Var = (Expr);                                                           \
  if (!Var)                                                                    \
    return Var.takeError();

  for (uint8_t T = 0; T < TableId::NumTables; ++T) {
    uint32_t Count = RowCounts[T];
    if (Count == 0)
      continue;
    switch (static_cast<TableId>(T)) {
    case TableId::Module:
      Out.Tables.Modules.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Gen, R.readU16());
        CHECK_READ(Name, readStr());
        CHECK_READ(Mvid, readGuid());
        CHECK_READ(EncId, readGuid());
        CHECK_READ(EncBaseId, readGuid());
        Out.Tables.Modules.push_back({*Gen, *Name, *Mvid, *EncId, *EncBaseId});
      }
      break;
    case TableId::TypeRef:
      Out.Tables.TypeRefs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Scope, readCI(CodedIndexKind::ResolutionScope));
        CHECK_READ(Name, readStr());
        CHECK_READ(NS, readStr());
        Out.Tables.TypeRefs.push_back({*Scope, *Name, *NS});
      }
      break;
    case TableId::TypeDef:
      Out.Tables.TypeDefs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Flags, R.readU32());
        CHECK_READ(Name, readStr());
        CHECK_READ(NS, readStr());
        CHECK_READ(Extends, readCI(CodedIndexKind::TypeDefOrRef));
        CHECK_READ(FieldList, readListTbl(TableId::Field, TableId::FieldPtr));
        CHECK_READ(MethodList,
                   readListTbl(TableId::MethodDef, TableId::MethodPtr));
        Out.Tables.TypeDefs.push_back(
            {*Flags, *Name, *NS, *Extends, *FieldList, *MethodList});
      }
      break;
    case TableId::FieldPtr:
      Out.Tables.FieldPtrs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Idx, readTbl(TableId::Field));
        Out.Tables.FieldPtrs.push_back(*Idx);
      }
      break;
    case TableId::Field:
      Out.Tables.Fields.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Flags, R.readU16());
        CHECK_READ(Name, readStr());
        CHECK_READ(Sig, readBlob());
        Out.Tables.Fields.push_back({*Flags, *Name, *Sig});
      }
      break;
    case TableId::MethodPtr:
      Out.Tables.MethodPtrs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Idx, readTbl(TableId::MethodDef));
        Out.Tables.MethodPtrs.push_back(*Idx);
      }
      break;
    case TableId::MethodDef:
      Out.Tables.MethodDefs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(RVA, R.readU32());
        CHECK_READ(ImplFlags, R.readU16());
        CHECK_READ(Flags, R.readU16());
        CHECK_READ(Name, readStr());
        CHECK_READ(Sig, readBlob());
        CHECK_READ(ParamList, readListTbl(TableId::Param, TableId::ParamPtr));
        Out.Tables.MethodDefs.push_back(
            {*RVA, *ImplFlags, *Flags, *Name, *Sig, *ParamList});
      }
      break;
    case TableId::ParamPtr:
      Out.Tables.ParamPtrs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Idx, readTbl(TableId::Param));
        Out.Tables.ParamPtrs.push_back(*Idx);
      }
      break;
    case TableId::Param:
      Out.Tables.Params.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Flags, R.readU16());
        CHECK_READ(Seq, R.readU16());
        CHECK_READ(Name, readStr());
        Out.Tables.Params.push_back({*Flags, *Seq, *Name});
      }
      break;
    case TableId::InterfaceImpl:
      Out.Tables.InterfaceImpls.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Cls, readTbl(TableId::TypeDef));
        CHECK_READ(Itf, readCI(CodedIndexKind::TypeDefOrRef));
        Out.Tables.InterfaceImpls.push_back({*Cls, *Itf});
      }
      break;
    case TableId::MemberRef:
      Out.Tables.MemberRefs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Cls, readCI(CodedIndexKind::MemberRefParent));
        CHECK_READ(Name, readStr());
        CHECK_READ(Sig, readBlob());
        Out.Tables.MemberRefs.push_back({*Cls, *Name, *Sig});
      }
      break;
    case TableId::Constant:
      Out.Tables.Constants.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Type, R.readU8());
        CHECK_READ(Pad, R.readU8());
        (void)Pad;
        CHECK_READ(Parent, readCI(CodedIndexKind::HasConstant));
        CHECK_READ(Val, readBlob());
        Out.Tables.Constants.push_back({*Type, *Parent, *Val});
      }
      break;
    case TableId::CustomAttribute:
      Out.Tables.CustomAttributes.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Parent, readCI(CodedIndexKind::HasCustomAttribute));
        CHECK_READ(Type, readCI(CodedIndexKind::CustomAttributeType));
        CHECK_READ(Val, readBlob());
        Out.Tables.CustomAttributes.push_back({*Parent, *Type, *Val});
      }
      break;
    case TableId::FieldMarshal:
      Out.Tables.FieldMarshals.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Parent, readCI(CodedIndexKind::HasFieldMarshal));
        CHECK_READ(Native, readBlob());
        Out.Tables.FieldMarshals.push_back({*Parent, *Native});
      }
      break;
    case TableId::DeclSecurity:
      Out.Tables.DeclSecurities.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Action, R.readU16());
        CHECK_READ(Parent, readCI(CodedIndexKind::HasDeclSecurity));
        CHECK_READ(Perm, readBlob());
        Out.Tables.DeclSecurities.push_back({*Action, *Parent, *Perm});
      }
      break;
    case TableId::ClassLayout:
      Out.Tables.ClassLayouts.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Pack, R.readU16());
        CHECK_READ(Size, R.readU32());
        CHECK_READ(Parent, readTbl(TableId::TypeDef));
        Out.Tables.ClassLayouts.push_back({*Pack, *Size, *Parent});
      }
      break;
    case TableId::FieldLayout:
      Out.Tables.FieldLayouts.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Offset, R.readU32());
        CHECK_READ(Field, readTbl(TableId::Field));
        Out.Tables.FieldLayouts.push_back({*Offset, *Field});
      }
      break;
    case TableId::StandAloneSig:
      Out.Tables.StandAloneSigs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Sig, readBlob());
        Out.Tables.StandAloneSigs.push_back({*Sig});
      }
      break;
    case TableId::EventMap:
      Out.Tables.EventMaps.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Parent, readTbl(TableId::TypeDef));
        CHECK_READ(List, readListTbl(TableId::Event, TableId::EventPtr));
        Out.Tables.EventMaps.push_back({*Parent, *List});
      }
      break;
    case TableId::EventPtr:
      Out.Tables.EventPtrs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Idx, readTbl(TableId::Event));
        Out.Tables.EventPtrs.push_back(*Idx);
      }
      break;
    case TableId::Event:
      Out.Tables.Events.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Flags, R.readU16());
        CHECK_READ(Name, readStr());
        CHECK_READ(Type, readCI(CodedIndexKind::TypeDefOrRef));
        Out.Tables.Events.push_back({*Flags, *Name, *Type});
      }
      break;
    case TableId::PropertyMap:
      Out.Tables.PropertyMaps.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Parent, readTbl(TableId::TypeDef));
        CHECK_READ(List, readListTbl(TableId::Property, TableId::PropertyPtr));
        Out.Tables.PropertyMaps.push_back({*Parent, *List});
      }
      break;
    case TableId::PropertyPtr:
      Out.Tables.PropertyPtrs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Idx, readTbl(TableId::Property));
        Out.Tables.PropertyPtrs.push_back(*Idx);
      }
      break;
    case TableId::Property:
      Out.Tables.Properties.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Flags, R.readU16());
        CHECK_READ(Name, readStr());
        CHECK_READ(Type, readBlob());
        Out.Tables.Properties.push_back({*Flags, *Name, *Type});
      }
      break;
    case TableId::MethodSemantics:
      Out.Tables.MethodSemantics.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Sem, R.readU16());
        CHECK_READ(Method, readTbl(TableId::MethodDef));
        CHECK_READ(Assoc, readCI(CodedIndexKind::HasSemantics));
        Out.Tables.MethodSemantics.push_back({*Sem, *Method, *Assoc});
      }
      break;
    case TableId::MethodImpl:
      Out.Tables.MethodImpls.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Cls, readTbl(TableId::TypeDef));
        CHECK_READ(Body, readCI(CodedIndexKind::MethodDefOrRef));
        CHECK_READ(Decl, readCI(CodedIndexKind::MethodDefOrRef));
        Out.Tables.MethodImpls.push_back({*Cls, *Body, *Decl});
      }
      break;
    case TableId::ModuleRef:
      Out.Tables.ModuleRefs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Name, readStr());
        Out.Tables.ModuleRefs.push_back({*Name});
      }
      break;
    case TableId::TypeSpec:
      Out.Tables.TypeSpecs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Sig, readBlob());
        Out.Tables.TypeSpecs.push_back({*Sig});
      }
      break;
    case TableId::ImplMap:
      Out.Tables.ImplMaps.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Flags, R.readU16());
        CHECK_READ(Member, readCI(CodedIndexKind::MemberForwarded));
        CHECK_READ(Name, readStr());
        CHECK_READ(Scope, readTbl(TableId::ModuleRef));
        Out.Tables.ImplMaps.push_back({*Flags, *Member, *Name, *Scope});
      }
      break;
    case TableId::FieldRVA:
      Out.Tables.FieldRVAs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(RVA, R.readU32());
        CHECK_READ(Field, readTbl(TableId::Field));
        Out.Tables.FieldRVAs.push_back({*RVA, *Field});
      }
      break;
    case TableId::ENCLog:
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Tok, R.readU32());
        CHECK_READ(Func, R.readU32());
        (void)Tok;
        (void)Func;
      }
      break;
    case TableId::ENCMap:
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Tok, R.readU32());
        (void)Tok;
      }
      break;
    case TableId::Assembly:
      Out.Tables.Assemblies.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(HashAlg, R.readU32());
        CHECK_READ(MajV, R.readU16());
        CHECK_READ(MinV, R.readU16());
        CHECK_READ(BldV, R.readU16());
        CHECK_READ(RevV, R.readU16());
        CHECK_READ(Flags, R.readU32());
        CHECK_READ(PubKey, readBlob());
        CHECK_READ(Name, readStr());
        CHECK_READ(Culture, readStr());
        Out.Tables.Assemblies.push_back(
            {*HashAlg, *MajV, *MinV, *BldV, *RevV, *Flags, *PubKey, *Name,
             *Culture});
      }
      break;
    case TableId::AssemblyProcessor:
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Proc, R.readU32());
        (void)Proc;
      }
      break;
    case TableId::AssemblyOS:
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(P, R.readU32());
        CHECK_READ(M1, R.readU32());
        CHECK_READ(M2, R.readU32());
        (void)P;
        (void)M1;
        (void)M2;
      }
      break;
    case TableId::AssemblyRef:
      Out.Tables.AssemblyRefs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(MajV, R.readU16());
        CHECK_READ(MinV, R.readU16());
        CHECK_READ(BldV, R.readU16());
        CHECK_READ(RevV, R.readU16());
        CHECK_READ(Flags, R.readU32());
        CHECK_READ(PubKey, readBlob());
        CHECK_READ(Name, readStr());
        CHECK_READ(Culture, readStr());
        CHECK_READ(Hash, readBlob());
        Out.Tables.AssemblyRefs.push_back(
            {*MajV, *MinV, *BldV, *RevV, *Flags, *PubKey, *Name, *Culture,
             *Hash});
      }
      break;
    case TableId::AssemblyRefProcessor:
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Proc, R.readU32());
        CHECK_READ(AR, readTbl(TableId::AssemblyRef));
        (void)Proc;
        (void)AR;
      }
      break;
    case TableId::AssemblyRefOS:
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(P, R.readU32());
        CHECK_READ(M1, R.readU32());
        CHECK_READ(M2, R.readU32());
        CHECK_READ(AR, readTbl(TableId::AssemblyRef));
        (void)P;
        (void)M1;
        (void)M2;
        (void)AR;
      }
      break;
    case TableId::File:
      Out.Tables.Files.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Flags, R.readU32());
        CHECK_READ(Name, readStr());
        CHECK_READ(Hash, readBlob());
        Out.Tables.Files.push_back({*Flags, *Name, *Hash});
      }
      break;
    case TableId::ExportedType:
      Out.Tables.ExportedTypes.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Flags, R.readU32());
        CHECK_READ(TDId, R.readU32());
        CHECK_READ(Name, readStr());
        CHECK_READ(NS, readStr());
        CHECK_READ(Impl, readCI(CodedIndexKind::Implementation));
        Out.Tables.ExportedTypes.push_back({*Flags, *TDId, *Name, *NS, *Impl});
      }
      break;
    case TableId::ManifestResource:
      Out.Tables.ManifestResources.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Off, R.readU32());
        CHECK_READ(Flags, R.readU32());
        CHECK_READ(Name, readStr());
        CHECK_READ(Impl, readCI(CodedIndexKind::Implementation));
        Out.Tables.ManifestResources.push_back({*Off, *Flags, *Name, *Impl});
      }
      break;
    case TableId::NestedClass:
      Out.Tables.NestedClasses.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Nested, readTbl(TableId::TypeDef));
        CHECK_READ(Enclosing, readTbl(TableId::TypeDef));
        Out.Tables.NestedClasses.push_back({*Nested, *Enclosing});
      }
      break;
    case TableId::GenericParam:
      Out.Tables.GenericParams.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Num, R.readU16());
        CHECK_READ(Flags, R.readU16());
        CHECK_READ(Owner, readCI(CodedIndexKind::TypeOrMethodDef));
        CHECK_READ(Name, readStr());
        Out.Tables.GenericParams.push_back({*Num, *Flags, *Owner, *Name});
      }
      break;
    case TableId::MethodSpec:
      Out.Tables.MethodSpecs.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Method, readCI(CodedIndexKind::MethodDefOrRef));
        CHECK_READ(Inst, readBlob());
        Out.Tables.MethodSpecs.push_back({*Method, *Inst});
      }
      break;
    case TableId::GenericParamConstraint:
      Out.Tables.GenericParamConstraints.reserve(Count);
      for (uint32_t I = 0; I < Count; ++I) {
        CHECK_READ(Owner, readTbl(TableId::GenericParam));
        CHECK_READ(Constraint, readCI(CodedIndexKind::TypeDefOrRef));
        Out.Tables.GenericParamConstraints.push_back({*Owner, *Constraint});
      }
      break;
    default:
      break;
    }
  }
#undef CHECK_READ

  return Error::success();
}

Expected<WinMDFile> llvm::object::winmd::parseMetadata(ArrayRef<uint8_t> Data) {
  if (Data.size() < 20)
    return makeWinMDError("metadata buffer too small");
  if (read32le(Data.data()) != 0x424A5342u) // "BSJB"
    return makeWinMDError("invalid ECMA-335 metadata signature (expected BSJB)");

  WinMDFile File;
  ByteReader R(Data, 4);
  auto Maj = R.readU16();
  auto Min = R.readU16();
  auto Res = R.readU32();
  auto VerLen = R.readU32();
  if (!Maj || !Min || !Res || !VerLen)
    return makeWinMDError("truncated BSJB root header");

  File.MajorVersion = *Maj;
  File.MinorVersion = *Min;
  if (!R.has(*VerLen))
    return makeWinMDError("truncated BSJB version string");

  StringRef RawVer(reinterpret_cast<const char *>(Data.data() + R.Pos), *VerLen);
  size_t NulPos = RawVer.find('\0');
  File.VersionString = (NulPos == StringRef::npos ? RawVer : RawVer.slice(0, NulPos)).str();
  R.Pos += alignTo(*VerLen, 4);

  auto Flags = R.readU16();
  auto NumStreams = R.readU16();
  if (!Flags || !NumStreams)
    return makeWinMDError("truncated BSJB stream count");

  ArrayRef<uint8_t> TableStreamData;
  bool FoundTableStream = false;

  for (uint16_t I = 0; I < *NumStreams; ++I) {
    auto Off = R.readU32();
    auto Size = R.readU32();
    if (!Off || !Size)
      return makeWinMDError("truncated BSJB stream header");

    size_t NameStart = R.Pos;
    while (R.Pos < Data.size() && Data[R.Pos] != 0)
      ++R.Pos;
    if (R.Pos >= Data.size())
      return makeWinMDError("unterminated BSJB stream name");
    StringRef StreamName(
        reinterpret_cast<const char *>(Data.data() + NameStart),
        R.Pos - NameStart);
    ++R.Pos; // NUL
    R.Pos = alignTo(R.Pos, 4);

    if (static_cast<uint64_t>(*Off) + *Size > Data.size())
      return makeWinMDError("stream '" + StreamName + "' extends past metadata end");

    ArrayRef<uint8_t> Payload = Data.slice(*Off, *Size);
    if (StreamName == "#~") {
      File.IsCompressed = true;
      TableStreamData = Payload;
      FoundTableStream = true;
    } else if (StreamName == "#-") {
      File.IsCompressed = false;
      TableStreamData = Payload;
      FoundTableStream = true;
    } else if (StreamName == "#Strings") {
      File.StringsHeap.assign(Payload.begin(), Payload.end());
    } else if (StreamName == "#US") {
      File.USHeap.assign(Payload.begin(), Payload.end());
    } else if (StreamName == "#GUID") {
      File.GuidHeap.assign(Payload.begin(), Payload.end());
    } else if (StreamName == "#Blob") {
      File.BlobHeap.assign(Payload.begin(), Payload.end());
    }
  }

  if (!FoundTableStream)
    return makeWinMDError("missing #~ or #- table stream");

  if (Error E = parseTableStream(TableStreamData, File))
    return std::move(E);

  return File;
}

Expected<WinMDFile> llvm::object::winmd::parseWinMD(ArrayRef<uint8_t> Data) {
  if (Data.size() >= 4 && read32le(Data.data()) == 0x424A5342u)
    return parseMetadata(Data);

  if (Data.size() < 0x40 || Data[0] != 'M' || Data[1] != 'Z')
    return makeWinMDError("input is neither a PE .winmd nor raw BSJB metadata");

  uint32_t PEOffset = read32le(Data.data() + 0x3C);
  if (PEOffset + 24 > Data.size() ||
      std::memcmp(Data.data() + PEOffset, "PE\0\0", 4) != 0)
    return makeWinMDError("invalid PE signature in .winmd");

  size_t CoffOff = PEOffset + 4;
  uint16_t NumSections = read16le(Data.data() + CoffOff + 2);
  uint16_t OptHdrSize = read16le(Data.data() + CoffOff + 16);
  size_t OptOff = CoffOff + 20;
  if (OptOff + OptHdrSize > Data.size() || OptHdrSize < 0x60)
    return makeWinMDError("truncated PE optional header");

  uint16_t OptMagic = read16le(Data.data() + OptOff);
  size_t DataDirOff = 0;
  uint32_t NumRvaAndSizes = 0;
  if (OptMagic == 0x010Bu) { // PE32
    if (OptHdrSize < 0x60)
      return makeWinMDError("truncated PE32 optional header");
    NumRvaAndSizes = read32le(Data.data() + OptOff + 92);
    DataDirOff = OptOff + 96;
  } else if (OptMagic == 0x020Bu) { // PE32+
    if (OptHdrSize < 0x70)
      return makeWinMDError("truncated PE32+ optional header");
    NumRvaAndSizes = read32le(Data.data() + OptOff + 108);
    DataDirOff = OptOff + 112;
  } else {
    return makeWinMDError("unsupported PE optional header magic");
  }

  if (NumRvaAndSizes <= 14 || DataDirOff + 15 * 8 > Data.size())
    return makeWinMDError("PE file lacks COM Descriptor DataDirectory[14]");

  uint32_t CorRVA = read32le(Data.data() + DataDirOff + 14 * 8);
  uint32_t CorSize = read32le(Data.data() + DataDirOff + 14 * 8 + 4);
  if (CorRVA == 0 || CorSize < 0x48)
    return makeWinMDError("PE file has empty or invalid IMAGE_COR20_HEADER");

  size_t SecOff = OptOff + OptHdrSize;
  if (SecOff + static_cast<size_t>(NumSections) * 40 > Data.size())
    return makeWinMDError("truncated PE section table");

  auto rvaToFileOff = [&](uint32_t RVA, uint32_t Size) -> Expected<size_t> {
    for (uint16_t S = 0; S < NumSections; ++S) {
      size_t H = SecOff + static_cast<size_t>(S) * 40;
      uint32_t VirtSize = read32le(Data.data() + H + 8);
      uint32_t VirtAddr = read32le(Data.data() + H + 12);
      uint32_t RawSize = read32le(Data.data() + H + 16);
      uint32_t RawPtr = read32le(Data.data() + H + 20);
      uint32_t Span = std::max(VirtSize, RawSize);
      if (RVA >= VirtAddr && RVA < VirtAddr + Span) {
        size_t FileOff = RawPtr + (RVA - VirtAddr);
        if (FileOff + Size > Data.size())
          return makeWinMDError("RVA range extends past end of PE file");
        return FileOff;
      }
    }
    return makeWinMDError("could not map RVA to PE section");
  };

  auto CorFileOff = rvaToFileOff(CorRVA, 0x48);
  if (!CorFileOff)
    return CorFileOff.takeError();

  const uint8_t *Cor = Data.data() + *CorFileOff;
  uint32_t MetaRVA = read32le(Cor + 8);
  uint32_t MetaSize = read32le(Cor + 12);
  uint32_t CorFlags = read32le(Cor + 16);
  uint32_t SnRVA = read32le(Cor + 32);
  uint32_t SnSize = read32le(Cor + 36);

  if (MetaRVA == 0 || MetaSize < 20)
    return makeWinMDError("IMAGE_COR20_HEADER has invalid MetaData directory");

  auto MetaFileOff = rvaToFileOff(MetaRVA, MetaSize);
  if (!MetaFileOff)
    return MetaFileOff.takeError();

  auto Parsed = parseMetadata(Data.slice(*MetaFileOff, MetaSize));
  if (!Parsed)
    return Parsed.takeError();

  Parsed->HasPEContainer = true;
  Parsed->CorFlags = CorFlags;
  Parsed->StrongNameSigRVA = SnRVA;
  Parsed->StrongNameSigSize = SnSize;
  return Parsed;
}

//===----------------------------------------------------------------------===//
// WinMDBuilder Implementation
//===----------------------------------------------------------------------===//

WinMDBuilder::WinMDBuilder() {
  // ECMA-335: #Strings, #US, #Blob all start with a single 0 byte at offset 0.
  StringsHeap.push_back(0);
  USHeap.push_back(0);
  BlobHeap.push_back(0);
  StringCache[""] = 0;
  BlobCache[""] = 0;
}

uint32_t WinMDBuilder::addString(StringRef S) {
  if (S.empty())
    return 0;
  auto It = StringCache.find(S);
  if (It != StringCache.end())
    return It->second;
  uint32_t Off = static_cast<uint32_t>(StringsHeap.size());
  StringsHeap.insert(StringsHeap.end(), S.bytes_begin(), S.bytes_end());
  StringsHeap.push_back(0);
  StringCache[S] = Off;
  return Off;
}

uint32_t WinMDBuilder::addBlob(ArrayRef<uint8_t> Data) {
  if (Data.empty())
    return 0;
  StringRef Key(reinterpret_cast<const char *>(Data.data()), Data.size());
  auto It = BlobCache.find(Key);
  if (It != BlobCache.end())
    return It->second;
  uint32_t Off = static_cast<uint32_t>(BlobHeap.size());
  SmallVector<uint8_t, 4> LenBuf;
  encodeCompressedUInt(static_cast<uint32_t>(Data.size()), LenBuf);
  BlobHeap.insert(BlobHeap.end(), LenBuf.begin(), LenBuf.end());
  BlobHeap.insert(BlobHeap.end(), Data.begin(), Data.end());
  BlobCache[Key] = Off;
  return Off;
}

uint32_t WinMDBuilder::addGuid(ArrayRef<uint8_t> Guid16) {
  if (Guid16.size() != 16)
    return 0;
  StringRef Key(reinterpret_cast<const char *>(Guid16.data()), 16);
  auto It = GuidCache.find(Key);
  if (It != GuidCache.end())
    return It->second;
  GuidHeap.insert(GuidHeap.end(), Guid16.begin(), Guid16.end());
  uint32_t Idx1Based = static_cast<uint32_t>(GuidHeap.size() / 16);
  GuidCache[Key] = Idx1Based;
  return Idx1Based;
}

uint32_t WinMDBuilder::addUserString(StringRef UTF8) {
  if (UTF8.empty())
    return 0;
  SmallVector<UTF16, 32> U16;
  if (!convertUTF8ToUTF16String(UTF8, U16))
    return 0;
  uint32_t Off = static_cast<uint32_t>(USHeap.size());
  uint32_t ByteLen = static_cast<uint32_t>(U16.size() * 2 + 1);
  SmallVector<uint8_t, 4> LenBuf;
  encodeCompressedUInt(ByteLen, LenBuf);
  USHeap.insert(USHeap.end(), LenBuf.begin(), LenBuf.end());
  uint8_t HasSpecial = 0;
  for (UTF16 C : U16) {
    appendU16(USHeap, C);
    if (C > 0x7Fu || (C >= 0x01u && C <= 0x08u) ||
        (C >= 0x0Eu && C <= 0x1Fu) || C == 0x27u || C == 0x2Du || C == 0x7Fu)
      HasSpecial = 1;
  }
  USHeap.push_back(HasSpecial);
  return Off;
}

uint32_t WinMDBuilder::setModule(StringRef Name, ArrayRef<uint8_t> Mvid) {
  std::array<uint8_t, 16> Generated;
  ArrayRef<uint8_t> UseGuid = Mvid;
  if (UseGuid.size() != 16) {
    Generated = computeDeterministicGuid(("MVID:" + Name).str());
    UseGuid = Generated;
  }
  ModuleRow Row;
  Row.Generation = 0;
  Row.Name = addString(Name);
  Row.Mvid = addGuid(UseGuid);
  if (Tables.Modules.empty())
    Tables.Modules.push_back(Row);
  else
    Tables.Modules[0] = Row;
  return 1;
}

uint32_t WinMDBuilder::setAssembly(StringRef Name, uint16_t Major,
                                   uint16_t Minor, uint16_t Build, uint16_t Rev,
                                   uint32_t Flags, ArrayRef<uint8_t> PublicKey,
                                   uint32_t HashAlgId, StringRef Culture) {
  AssemblyRow Row;
  Row.HashAlgId = HashAlgId;
  Row.MajorVersion = Major;
  Row.MinorVersion = Minor;
  Row.BuildNumber = Build;
  Row.RevisionNumber = Rev;
  Row.Flags = Flags;
  Row.PublicKey = addBlob(PublicKey);
  Row.Name = addString(Name);
  Row.Culture = addString(Culture);
  if (Tables.Assemblies.empty())
    Tables.Assemblies.push_back(Row);
  else
    Tables.Assemblies[0] = Row;
  return 1;
}

uint32_t WinMDBuilder::addAssemblyRef(StringRef Name, uint16_t Major,
                                      uint16_t Minor, uint16_t Build,
                                      uint16_t Rev, uint32_t Flags,
                                      ArrayRef<uint8_t> PublicKeyOrToken,
                                      StringRef Culture,
                                      ArrayRef<uint8_t> HashValue) {
  uint32_t NameOff = addString(Name);
  uint32_t CultOff = addString(Culture);
  uint32_t KeyOff = addBlob(PublicKeyOrToken);
  uint32_t HashOff = addBlob(HashValue);
  for (size_t I = 0; I < Tables.AssemblyRefs.size(); ++I) {
    const auto &R = Tables.AssemblyRefs[I];
    if (R.Name == NameOff && R.MajorVersion == Major &&
        R.MinorVersion == Minor && R.BuildNumber == Build &&
        R.RevisionNumber == Rev && R.Flags == Flags &&
        R.PublicKeyOrToken == KeyOff && R.Culture == CultOff)
      return static_cast<uint32_t>(I + 1);
  }
  Tables.AssemblyRefs.push_back(
      {Major, Minor, Build, Rev, Flags, KeyOff, NameOff, CultOff, HashOff});
  return static_cast<uint32_t>(Tables.AssemblyRefs.size());
}

uint32_t WinMDBuilder::addModuleRef(StringRef Name) {
  uint32_t NameOff = addString(Name);
  for (size_t I = 0; I < Tables.ModuleRefs.size(); ++I) {
    if (Tables.ModuleRefs[I].Name == NameOff)
      return static_cast<uint32_t>(I + 1);
  }
  Tables.ModuleRefs.push_back({NameOff});
  return static_cast<uint32_t>(Tables.ModuleRefs.size());
}

uint32_t WinMDBuilder::addTypeRef(uint32_t ResolutionScope, StringRef Namespace,
                                  StringRef Name) {
  uint32_t NameOff = addString(Name);
  uint32_t NSOff = addString(Namespace);
  for (size_t I = 0; I < Tables.TypeRefs.size(); ++I) {
    const auto &R = Tables.TypeRefs[I];
    if (R.ResolutionScope == ResolutionScope && R.TypeName == NameOff &&
        R.TypeNamespace == NSOff)
      return static_cast<uint32_t>(I + 1);
  }
  Tables.TypeRefs.push_back({ResolutionScope, NameOff, NSOff});
  return static_cast<uint32_t>(Tables.TypeRefs.size());
}

uint32_t WinMDBuilder::addTypeDef(uint32_t Flags, StringRef Namespace,
                                  StringRef Name, uint32_t Extends) {
  TypeDefRow Row;
  Row.Flags = Flags;
  Row.TypeName = addString(Name);
  Row.TypeNamespace = addString(Namespace);
  Row.Extends = Extends;
  Row.FieldList = static_cast<uint32_t>(Tables.Fields.size() + 1);
  Row.MethodList = static_cast<uint32_t>(Tables.MethodDefs.size() + 1);
  Tables.TypeDefs.push_back(Row);
  return static_cast<uint32_t>(Tables.TypeDefs.size());
}

uint32_t WinMDBuilder::addField(uint16_t Flags, StringRef Name,
                                ArrayRef<uint8_t> SigBlob) {
  Tables.Fields.push_back({Flags, addString(Name), addBlob(SigBlob)});
  return static_cast<uint32_t>(Tables.Fields.size());
}

uint32_t WinMDBuilder::addMethodDef(uint32_t RVA, uint16_t ImplFlags,
                                    uint16_t Flags, StringRef Name,
                                    ArrayRef<uint8_t> SigBlob) {
  MethodDefRow Row;
  Row.RVA = RVA;
  Row.ImplFlags = ImplFlags;
  Row.Flags = Flags;
  Row.Name = addString(Name);
  Row.Signature = addBlob(SigBlob);
  Row.ParamList = static_cast<uint32_t>(Tables.Params.size() + 1);
  Tables.MethodDefs.push_back(Row);
  return static_cast<uint32_t>(Tables.MethodDefs.size());
}

uint32_t WinMDBuilder::addParam(uint16_t Flags, uint16_t Sequence,
                                StringRef Name) {
  Tables.Params.push_back({Flags, Sequence, addString(Name)});
  return static_cast<uint32_t>(Tables.Params.size());
}

uint32_t WinMDBuilder::addInterfaceImpl(uint32_t ClassTypeDef,
                                        uint32_t InterfaceCodedIdx) {
  for (size_t I = 0; I < Tables.InterfaceImpls.size(); ++I) {
    if (Tables.InterfaceImpls[I].Class == ClassTypeDef &&
        Tables.InterfaceImpls[I].Interface == InterfaceCodedIdx)
      return static_cast<uint32_t>(I + 1);
  }
  Tables.InterfaceImpls.push_back({ClassTypeDef, InterfaceCodedIdx});
  return static_cast<uint32_t>(Tables.InterfaceImpls.size());
}

uint32_t WinMDBuilder::addMemberRef(uint32_t ClassCodedIdx, StringRef Name,
                                    ArrayRef<uint8_t> SigBlob) {
  uint32_t NameOff = addString(Name);
  uint32_t SigOff = addBlob(SigBlob);
  for (size_t I = 0; I < Tables.MemberRefs.size(); ++I) {
    const auto &R = Tables.MemberRefs[I];
    if (R.Class == ClassCodedIdx && R.Name == NameOff && R.Signature == SigOff)
      return static_cast<uint32_t>(I + 1);
  }
  Tables.MemberRefs.push_back({ClassCodedIdx, NameOff, SigOff});
  return static_cast<uint32_t>(Tables.MemberRefs.size());
}

uint32_t WinMDBuilder::addConstant(uint8_t Type, uint32_t ParentCodedIdx,
                                   ArrayRef<uint8_t> ValueBlob) {
  Tables.Constants.push_back({Type, ParentCodedIdx, addBlob(ValueBlob)});
  return static_cast<uint32_t>(Tables.Constants.size());
}

uint32_t WinMDBuilder::addCustomAttribute(uint32_t ParentCodedIdx,
                                          uint32_t TypeCodedIdx,
                                          ArrayRef<uint8_t> ValueBlob) {
  uint32_t ValOff = addBlob(ValueBlob);
  for (size_t I = 0; I < Tables.CustomAttributes.size(); ++I) {
    const auto &R = Tables.CustomAttributes[I];
    if (R.Parent == ParentCodedIdx && R.Type == TypeCodedIdx &&
        R.Value == ValOff)
      return static_cast<uint32_t>(I + 1);
  }
  Tables.CustomAttributes.push_back({ParentCodedIdx, TypeCodedIdx, ValOff});
  return static_cast<uint32_t>(Tables.CustomAttributes.size());
}

uint32_t WinMDBuilder::addFieldMarshal(uint32_t ParentCodedIdx,
                                       ArrayRef<uint8_t> NativeTypeBlob) {
  Tables.FieldMarshals.push_back({ParentCodedIdx, addBlob(NativeTypeBlob)});
  return static_cast<uint32_t>(Tables.FieldMarshals.size());
}

uint32_t WinMDBuilder::addDeclSecurity(uint16_t Action, uint32_t ParentCodedIdx,
                                       ArrayRef<uint8_t> PermBlob) {
  Tables.DeclSecurities.push_back({Action, ParentCodedIdx, addBlob(PermBlob)});
  return static_cast<uint32_t>(Tables.DeclSecurities.size());
}

uint32_t WinMDBuilder::addClassLayout(uint16_t PackingSize, uint32_t ClassSize,
                                      uint32_t ParentTypeDef) {
  Tables.ClassLayouts.push_back({PackingSize, ClassSize, ParentTypeDef});
  return static_cast<uint32_t>(Tables.ClassLayouts.size());
}

uint32_t WinMDBuilder::addFieldLayout(uint32_t Offset, uint32_t FieldIdx) {
  Tables.FieldLayouts.push_back({Offset, FieldIdx});
  return static_cast<uint32_t>(Tables.FieldLayouts.size());
}

uint32_t WinMDBuilder::addStandAloneSig(ArrayRef<uint8_t> SigBlob) {
  Tables.StandAloneSigs.push_back({addBlob(SigBlob)});
  return static_cast<uint32_t>(Tables.StandAloneSigs.size());
}

uint32_t WinMDBuilder::addEventMap(uint32_t ParentTypeDef, uint32_t EventList) {
  Tables.EventMaps.push_back({ParentTypeDef, EventList});
  return static_cast<uint32_t>(Tables.EventMaps.size());
}

uint32_t WinMDBuilder::addEvent(uint16_t EventFlags, StringRef Name,
                                uint32_t EventTypeCodedIdx) {
  Tables.Events.push_back({EventFlags, addString(Name), EventTypeCodedIdx});
  return static_cast<uint32_t>(Tables.Events.size());
}

uint32_t WinMDBuilder::addPropertyMap(uint32_t ParentTypeDef,
                                      uint32_t PropertyList) {
  Tables.PropertyMaps.push_back({ParentTypeDef, PropertyList});
  return static_cast<uint32_t>(Tables.PropertyMaps.size());
}

uint32_t WinMDBuilder::addProperty(uint16_t Flags, StringRef Name,
                                   ArrayRef<uint8_t> TypeSigBlob) {
  Tables.Properties.push_back({Flags, addString(Name), addBlob(TypeSigBlob)});
  return static_cast<uint32_t>(Tables.Properties.size());
}

uint32_t WinMDBuilder::addMethodSemantics(uint16_t Semantics,
                                          uint32_t MethodDefIdx,
                                          uint32_t AssocCodedIdx) {
  Tables.MethodSemantics.push_back({Semantics, MethodDefIdx, AssocCodedIdx});
  return static_cast<uint32_t>(Tables.MethodSemantics.size());
}

uint32_t WinMDBuilder::addMethodImpl(uint32_t ClassTypeDef,
                                     uint32_t BodyCodedIdx,
                                     uint32_t DeclCodedIdx) {
  Tables.MethodImpls.push_back({ClassTypeDef, BodyCodedIdx, DeclCodedIdx});
  return static_cast<uint32_t>(Tables.MethodImpls.size());
}

uint32_t WinMDBuilder::addTypeSpec(ArrayRef<uint8_t> SigBlob) {
  uint32_t SigOff = addBlob(SigBlob);
  for (size_t I = 0; I < Tables.TypeSpecs.size(); ++I) {
    if (Tables.TypeSpecs[I].Signature == SigOff)
      return static_cast<uint32_t>(I + 1);
  }
  Tables.TypeSpecs.push_back({SigOff});
  return static_cast<uint32_t>(Tables.TypeSpecs.size());
}

uint32_t WinMDBuilder::addImplMap(uint16_t MappingFlags,
                                  uint32_t MemberForwardedCodedIdx,
                                  StringRef ImportName, uint32_t ModuleRefIdx) {
  Tables.ImplMaps.push_back(
      {MappingFlags, MemberForwardedCodedIdx, addString(ImportName),
       ModuleRefIdx});
  return static_cast<uint32_t>(Tables.ImplMaps.size());
}

uint32_t WinMDBuilder::addFieldRVA(uint32_t RVA, uint32_t FieldIdx) {
  Tables.FieldRVAs.push_back({RVA, FieldIdx});
  return static_cast<uint32_t>(Tables.FieldRVAs.size());
}

uint32_t WinMDBuilder::addNestedClass(uint32_t NestedTypeDef,
                                      uint32_t EnclosingTypeDef) {
  Tables.NestedClasses.push_back({NestedTypeDef, EnclosingTypeDef});
  return static_cast<uint32_t>(Tables.NestedClasses.size());
}

uint32_t WinMDBuilder::addGenericParam(uint16_t Number, uint16_t Flags,
                                       uint32_t OwnerCodedIdx, StringRef Name) {
  Tables.GenericParams.push_back({Number, Flags, OwnerCodedIdx, addString(Name)});
  return static_cast<uint32_t>(Tables.GenericParams.size());
}

uint32_t WinMDBuilder::addMethodSpec(uint32_t MethodCodedIdx,
                                     ArrayRef<uint8_t> InstBlob) {
  Tables.MethodSpecs.push_back({MethodCodedIdx, addBlob(InstBlob)});
  return static_cast<uint32_t>(Tables.MethodSpecs.size());
}

uint32_t WinMDBuilder::addGenericParamConstraint(uint32_t OwnerGPIdx,
                                                 uint32_t ConstraintCodedIdx) {
  Tables.GenericParamConstraints.push_back({OwnerGPIdx, ConstraintCodedIdx});
  return static_cast<uint32_t>(Tables.GenericParamConstraints.size());
}

std::vector<uint8_t>
WinMDBuilder::serializeMetadata(const WriteOptions &Opts) const {
  // Make a local sorted copy of the tables to satisfy ECMA-335 II.22 sorting.
  MetadataTables Sorted = Tables;

  // Note: InterfaceImpl rows may be referenced by HasCustomAttribute (e.g.
  // DefaultAttribute on InterfaceImpl). Track permutation if we sort
  // InterfaceImpl so CustomAttribute parents stay exact!
  if (!Sorted.InterfaceImpls.empty()) {
    std::vector<uint32_t> Order(Sorted.InterfaceImpls.size());
    for (uint32_t I = 0; I < Order.size(); ++I)
      Order[I] = I;
    std::stable_sort(Order.begin(), Order.end(), [&](uint32_t A, uint32_t B) {
      return Sorted.InterfaceImpls[A].Class < Sorted.InterfaceImpls[B].Class;
    });
    std::vector<uint32_t> OldToNew(Order.size() + 1, 0);
    std::vector<InterfaceImplRow> Reordered;
    Reordered.reserve(Order.size());
    for (uint32_t NewIdx = 0; NewIdx < Order.size(); ++NewIdx) {
      OldToNew[Order[NewIdx] + 1] = NewIdx + 1;
      Reordered.push_back(Sorted.InterfaceImpls[Order[NewIdx]]);
    }
    Sorted.InterfaceImpls = std::move(Reordered);
    for (auto &CA : Sorted.CustomAttributes) {
      auto [Tbl, Row] =
          decodeCodedIndex(CodedIndexKind::HasCustomAttribute, CA.Parent);
      if (Tbl == TableId::InterfaceImpl && Row >= 1 && Row < OldToNew.size())
        CA.Parent = encodeCodedIndex(CodedIndexKind::HasCustomAttribute,
                                     TableId::InterfaceImpl, OldToNew[Row]);
    }
  }

  // Track GenericParam sorting if GenericParamConstraint or CustomAttribute
  // references it.
  if (!Sorted.GenericParams.empty()) {
    std::vector<uint32_t> Order(Sorted.GenericParams.size());
    for (uint32_t I = 0; I < Order.size(); ++I)
      Order[I] = I;
    std::stable_sort(Order.begin(), Order.end(), [&](uint32_t A, uint32_t B) {
      return std::tie(Sorted.GenericParams[A].Owner,
                      Sorted.GenericParams[A].Number) <
             std::tie(Sorted.GenericParams[B].Owner,
                      Sorted.GenericParams[B].Number);
    });
    std::vector<uint32_t> OldToNew(Order.size() + 1, 0);
    std::vector<GenericParamRow> Reordered;
    Reordered.reserve(Order.size());
    for (uint32_t NewIdx = 0; NewIdx < Order.size(); ++NewIdx) {
      OldToNew[Order[NewIdx] + 1] = NewIdx + 1;
      Reordered.push_back(Sorted.GenericParams[Order[NewIdx]]);
    }
    Sorted.GenericParams = std::move(Reordered);
    for (auto &GPC : Sorted.GenericParamConstraints) {
      if (GPC.Owner >= 1 && GPC.Owner < OldToNew.size())
        GPC.Owner = OldToNew[GPC.Owner];
    }
    for (auto &CA : Sorted.CustomAttributes) {
      auto [Tbl, Row] =
          decodeCodedIndex(CodedIndexKind::HasCustomAttribute, CA.Parent);
      if (Tbl == TableId::GenericParam && Row >= 1 && Row < OldToNew.size())
        CA.Parent = encodeCodedIndex(CodedIndexKind::HasCustomAttribute,
                                     TableId::GenericParam, OldToNew[Row]);
    }
  }

  std::stable_sort(
      Sorted.Constants.begin(), Sorted.Constants.end(),
      [](const ConstantRow &A, const ConstantRow &B) { return A.Parent < B.Parent; });
  std::stable_sort(Sorted.CustomAttributes.begin(), Sorted.CustomAttributes.end(),
                   [](const CustomAttributeRow &A, const CustomAttributeRow &B) {
                     return A.Parent < B.Parent;
                   });
  std::stable_sort(Sorted.FieldMarshals.begin(), Sorted.FieldMarshals.end(),
                   [](const FieldMarshalRow &A, const FieldMarshalRow &B) {
                     return A.Parent < B.Parent;
                   });
  std::stable_sort(Sorted.DeclSecurities.begin(), Sorted.DeclSecurities.end(),
                   [](const DeclSecurityRow &A, const DeclSecurityRow &B) {
                     return A.Parent < B.Parent;
                   });
  std::stable_sort(Sorted.ClassLayouts.begin(), Sorted.ClassLayouts.end(),
                   [](const ClassLayoutRow &A, const ClassLayoutRow &B) {
                     return A.Parent < B.Parent;
                   });
  std::stable_sort(Sorted.FieldLayouts.begin(), Sorted.FieldLayouts.end(),
                   [](const FieldLayoutRow &A, const FieldLayoutRow &B) {
                     return A.Field < B.Field;
                   });
  std::stable_sort(Sorted.MethodSemantics.begin(), Sorted.MethodSemantics.end(),
                   [](const MethodSemanticsRow &A, const MethodSemanticsRow &B) {
                     return A.Association < B.Association;
                   });
  std::stable_sort(Sorted.MethodImpls.begin(), Sorted.MethodImpls.end(),
                   [](const MethodImplRow &A, const MethodImplRow &B) {
                     return A.Class < B.Class;
                   });
  std::stable_sort(Sorted.ImplMaps.begin(), Sorted.ImplMaps.end(),
                   [](const ImplMapRow &A, const ImplMapRow &B) {
                     return A.MemberForwarded < B.MemberForwarded;
                   });
  std::stable_sort(Sorted.FieldRVAs.begin(), Sorted.FieldRVAs.end(),
                   [](const FieldRVARow &A, const FieldRVARow &B) {
                     return A.Field < B.Field;
                   });
  std::stable_sort(Sorted.NestedClasses.begin(), Sorted.NestedClasses.end(),
                   [](const NestedClassRow &A, const NestedClassRow &B) {
                     return A.NestedClass < B.NestedClass;
                   });
  std::stable_sort(
      Sorted.GenericParamConstraints.begin(),
      Sorted.GenericParamConstraints.end(),
      [](const GenericParamConstraintRow &A,
         const GenericParamConstraintRow &B) { return A.Owner < B.Owner; });

  uint32_t RowCounts[TableId::NumTables] = {};
  uint64_t ValidMask = 0;
  for (uint8_t T = 0; T < TableId::NumTables; ++T) {
    uint32_t Cnt = Sorted.getRowCount(static_cast<TableId>(T));
    RowCounts[T] = Cnt;
    if (Cnt > 0)
      ValidMask |= (1ULL << T);
  }

  // Standard ECMA-335 sorted tables mask.
  constexpr uint64_t StandardSortedMask =
      (1ULL << TableId::InterfaceImpl) | (1ULL << TableId::Constant) |
      (1ULL << TableId::CustomAttribute) | (1ULL << TableId::FieldMarshal) |
      (1ULL << TableId::DeclSecurity) | (1ULL << TableId::ClassLayout) |
      (1ULL << TableId::FieldLayout) | (1ULL << TableId::MethodSemantics) |
      (1ULL << TableId::MethodImpl) | (1ULL << TableId::ImplMap) |
      (1ULL << TableId::FieldRVA) | (1ULL << TableId::NestedClass) |
      (1ULL << TableId::GenericParam) |
      (1ULL << TableId::GenericParamConstraint);
  uint64_t SortedMask = Opts.EmitUncompressed ? 0ULL : (StandardSortedMask & ValidMask);

  bool StrWide = StringsHeap.size() >= 65536u;
  bool GuidWide = GuidHeap.size() >= 65536u;
  bool BlobWide = BlobHeap.size() >= 65536u;
  uint8_t HeapSizes = (StrWide ? 0x01u : 0u) | (GuidWide ? 0x02u : 0u) |
                      (BlobWide ? 0x04u : 0u);

  auto tblWide = [&](TableId T) { return RowCounts[T] >= 65536u; };
  auto ciWide = [&](CodedIndexKind K) { return isCodedIndexWide(K, RowCounts); };

  // Build #~ (or #-) table stream.
  std::vector<uint8_t> TableStream;
  appendU32(TableStream, 0);          // Reserved
  appendU8(TableStream, 2);           // MajorVersion = 2
  appendU8(TableStream, 0);           // MinorVersion = 0
  appendU8(TableStream, HeapSizes);   // HeapSizes
  appendU8(TableStream, 1);           // Reserved (1 per ECMA-335)
  appendU64(TableStream, ValidMask);  // Valid
  appendU64(TableStream, SortedMask); // Sorted

  for (uint8_t T = 0; T < TableId::NumTables; ++T) {
    if (RowCounts[T] > 0)
      appendU32(TableStream, RowCounts[T]);
  }

  for (const auto &R : Sorted.Modules) {
    appendU16(TableStream, R.Generation);
    appendIndex(TableStream, R.Name, StrWide);
    appendIndex(TableStream, R.Mvid, GuidWide);
    appendIndex(TableStream, R.EncId, GuidWide);
    appendIndex(TableStream, R.EncBaseId, GuidWide);
  }
  for (const auto &R : Sorted.TypeRefs) {
    appendIndex(TableStream, R.ResolutionScope,
                ciWide(CodedIndexKind::ResolutionScope));
    appendIndex(TableStream, R.TypeName, StrWide);
    appendIndex(TableStream, R.TypeNamespace, StrWide);
  }
  for (const auto &R : Sorted.TypeDefs) {
    appendU32(TableStream, R.Flags);
    appendIndex(TableStream, R.TypeName, StrWide);
    appendIndex(TableStream, R.TypeNamespace, StrWide);
    appendIndex(TableStream, R.Extends, ciWide(CodedIndexKind::TypeDefOrRef));
    appendIndex(TableStream, R.FieldList, tblWide(TableId::Field));
    appendIndex(TableStream, R.MethodList, tblWide(TableId::MethodDef));
  }
  for (const auto &R : Sorted.Fields) {
    appendU16(TableStream, R.Flags);
    appendIndex(TableStream, R.Name, StrWide);
    appendIndex(TableStream, R.Signature, BlobWide);
  }
  for (const auto &R : Sorted.MethodDefs) {
    appendU32(TableStream, R.RVA);
    appendU16(TableStream, R.ImplFlags);
    appendU16(TableStream, R.Flags);
    appendIndex(TableStream, R.Name, StrWide);
    appendIndex(TableStream, R.Signature, BlobWide);
    appendIndex(TableStream, R.ParamList, tblWide(TableId::Param));
  }
  for (const auto &R : Sorted.Params) {
    appendU16(TableStream, R.Flags);
    appendU16(TableStream, R.Sequence);
    appendIndex(TableStream, R.Name, StrWide);
  }
  for (const auto &R : Sorted.InterfaceImpls) {
    appendIndex(TableStream, R.Class, tblWide(TableId::TypeDef));
    appendIndex(TableStream, R.Interface, ciWide(CodedIndexKind::TypeDefOrRef));
  }
  for (const auto &R : Sorted.MemberRefs) {
    appendIndex(TableStream, R.Class, ciWide(CodedIndexKind::MemberRefParent));
    appendIndex(TableStream, R.Name, StrWide);
    appendIndex(TableStream, R.Signature, BlobWide);
  }
  for (const auto &R : Sorted.Constants) {
    appendU8(TableStream, R.Type);
    appendU8(TableStream, 0);
    appendIndex(TableStream, R.Parent, ciWide(CodedIndexKind::HasConstant));
    appendIndex(TableStream, R.Value, BlobWide);
  }
  for (const auto &R : Sorted.CustomAttributes) {
    appendIndex(TableStream, R.Parent,
                ciWide(CodedIndexKind::HasCustomAttribute));
    appendIndex(TableStream, R.Type,
                ciWide(CodedIndexKind::CustomAttributeType));
    appendIndex(TableStream, R.Value, BlobWide);
  }
  for (const auto &R : Sorted.FieldMarshals) {
    appendIndex(TableStream, R.Parent, ciWide(CodedIndexKind::HasFieldMarshal));
    appendIndex(TableStream, R.NativeType, BlobWide);
  }
  for (const auto &R : Sorted.DeclSecurities) {
    appendU16(TableStream, R.Action);
    appendIndex(TableStream, R.Parent, ciWide(CodedIndexKind::HasDeclSecurity));
    appendIndex(TableStream, R.PermissionSet, BlobWide);
  }
  for (const auto &R : Sorted.ClassLayouts) {
    appendU16(TableStream, R.PackingSize);
    appendU32(TableStream, R.ClassSize);
    appendIndex(TableStream, R.Parent, tblWide(TableId::TypeDef));
  }
  for (const auto &R : Sorted.FieldLayouts) {
    appendU32(TableStream, R.Offset);
    appendIndex(TableStream, R.Field, tblWide(TableId::Field));
  }
  for (const auto &R : Sorted.StandAloneSigs) {
    appendIndex(TableStream, R.Signature, BlobWide);
  }
  for (const auto &R : Sorted.EventMaps) {
    appendIndex(TableStream, R.Parent, tblWide(TableId::TypeDef));
    appendIndex(TableStream, R.EventList, tblWide(TableId::Event));
  }
  for (const auto &R : Sorted.Events) {
    appendU16(TableStream, R.EventFlags);
    appendIndex(TableStream, R.Name, StrWide);
    appendIndex(TableStream, R.EventType, ciWide(CodedIndexKind::TypeDefOrRef));
  }
  for (const auto &R : Sorted.PropertyMaps) {
    appendIndex(TableStream, R.Parent, tblWide(TableId::TypeDef));
    appendIndex(TableStream, R.PropertyList, tblWide(TableId::Property));
  }
  for (const auto &R : Sorted.Properties) {
    appendU16(TableStream, R.Flags);
    appendIndex(TableStream, R.Name, StrWide);
    appendIndex(TableStream, R.Type, BlobWide);
  }
  for (const auto &R : Sorted.MethodSemantics) {
    appendU16(TableStream, R.Semantics);
    appendIndex(TableStream, R.Method, tblWide(TableId::MethodDef));
    appendIndex(TableStream, R.Association, ciWide(CodedIndexKind::HasSemantics));
  }
  for (const auto &R : Sorted.MethodImpls) {
    appendIndex(TableStream, R.Class, tblWide(TableId::TypeDef));
    appendIndex(TableStream, R.MethodBody,
                ciWide(CodedIndexKind::MethodDefOrRef));
    appendIndex(TableStream, R.MethodDeclaration,
                ciWide(CodedIndexKind::MethodDefOrRef));
  }
  for (const auto &R : Sorted.ModuleRefs) {
    appendIndex(TableStream, R.Name, StrWide);
  }
  for (const auto &R : Sorted.TypeSpecs) {
    appendIndex(TableStream, R.Signature, BlobWide);
  }
  for (const auto &R : Sorted.ImplMaps) {
    appendU16(TableStream, R.MappingFlags);
    appendIndex(TableStream, R.MemberForwarded,
                ciWide(CodedIndexKind::MemberForwarded));
    appendIndex(TableStream, R.ImportName, StrWide);
    appendIndex(TableStream, R.ImportScope, tblWide(TableId::ModuleRef));
  }
  for (const auto &R : Sorted.FieldRVAs) {
    appendU32(TableStream, R.RVA);
    appendIndex(TableStream, R.Field, tblWide(TableId::Field));
  }
  for (const auto &R : Sorted.Assemblies) {
    appendU32(TableStream, R.HashAlgId);
    appendU16(TableStream, R.MajorVersion);
    appendU16(TableStream, R.MinorVersion);
    appendU16(TableStream, R.BuildNumber);
    appendU16(TableStream, R.RevisionNumber);
    appendU32(TableStream, R.Flags);
    appendIndex(TableStream, R.PublicKey, BlobWide);
    appendIndex(TableStream, R.Name, StrWide);
    appendIndex(TableStream, R.Culture, StrWide);
  }
  for (const auto &R : Sorted.AssemblyRefs) {
    appendU16(TableStream, R.MajorVersion);
    appendU16(TableStream, R.MinorVersion);
    appendU16(TableStream, R.BuildNumber);
    appendU16(TableStream, R.RevisionNumber);
    appendU32(TableStream, R.Flags);
    appendIndex(TableStream, R.PublicKeyOrToken, BlobWide);
    appendIndex(TableStream, R.Name, StrWide);
    appendIndex(TableStream, R.Culture, StrWide);
    appendIndex(TableStream, R.HashValue, BlobWide);
  }
  for (const auto &R : Sorted.Files) {
    appendU32(TableStream, R.Flags);
    appendIndex(TableStream, R.Name, StrWide);
    appendIndex(TableStream, R.HashValue, BlobWide);
  }
  for (const auto &R : Sorted.ExportedTypes) {
    appendU32(TableStream, R.Flags);
    appendU32(TableStream, R.TypeDefId);
    appendIndex(TableStream, R.TypeName, StrWide);
    appendIndex(TableStream, R.TypeNamespace, StrWide);
    appendIndex(TableStream, R.Implementation,
                ciWide(CodedIndexKind::Implementation));
  }
  for (const auto &R : Sorted.ManifestResources) {
    appendU32(TableStream, R.Offset);
    appendU32(TableStream, R.Flags);
    appendIndex(TableStream, R.Name, StrWide);
    appendIndex(TableStream, R.Implementation,
                ciWide(CodedIndexKind::Implementation));
  }
  for (const auto &R : Sorted.NestedClasses) {
    appendIndex(TableStream, R.NestedClass, tblWide(TableId::TypeDef));
    appendIndex(TableStream, R.EnclosingClass, tblWide(TableId::TypeDef));
  }
  for (const auto &R : Sorted.GenericParams) {
    appendU16(TableStream, R.Number);
    appendU16(TableStream, R.Flags);
    appendIndex(TableStream, R.Owner, ciWide(CodedIndexKind::TypeOrMethodDef));
    appendIndex(TableStream, R.Name, StrWide);
  }
  for (const auto &R : Sorted.MethodSpecs) {
    appendIndex(TableStream, R.Method, ciWide(CodedIndexKind::MethodDefOrRef));
    appendIndex(TableStream, R.Instantiation, BlobWide);
  }
  for (const auto &R : Sorted.GenericParamConstraints) {
    appendIndex(TableStream, R.Owner, tblWide(TableId::GenericParam));
    appendIndex(TableStream, R.Constraint,
                ciWide(CodedIndexKind::TypeDefOrRef));
  }
  padTo4(TableStream);

  std::vector<uint8_t> StrStream = StringsHeap;
  padTo4(StrStream);
  std::vector<uint8_t> USStream = USHeap;
  padTo4(USStream);
  std::vector<uint8_t> GuidStream = GuidHeap;
  if (GuidStream.empty())
    GuidStream.resize(16, 0);
  padTo4(GuidStream);
  std::vector<uint8_t> BlobStream = BlobHeap;
  padTo4(BlobStream);

  struct StreamEntry {
    const char *Name;
    const std::vector<uint8_t> *Data;
  };
  const char *TblName = Opts.EmitUncompressed ? "#-" : "#~";
  StreamEntry Streams[] = {
      {TblName, &TableStream},
      {"#Strings", &StrStream},
      {"#US", &USStream},
      {"#GUID", &GuidStream},
      {"#Blob", &BlobStream},
  };

  // Construct BSJB root header.
  std::vector<uint8_t> Out;
  appendU32(Out, 0x424A5342u); // "BSJB"
  appendU16(Out, 1);           // MajorVersion
  appendU16(Out, 1);           // MinorVersion
  appendU32(Out, 0);           // Reserved

  uint32_t VerPaddedLen =
      static_cast<uint32_t>(alignTo(Opts.VersionString.size() + 1, 4));
  appendU32(Out, VerPaddedLen);
  Out.insert(Out.end(), Opts.VersionString.begin(), Opts.VersionString.end());
  Out.resize(16 + VerPaddedLen, 0);

  appendU16(Out, 0); // Flags
  appendU16(Out, static_cast<uint16_t>(std::size(Streams)));

  // Compute stream header table total size to calculate exact offsets.
  size_t HeaderEnd = Out.size();
  for (const auto &S : Streams)
    HeaderEnd += 8 + alignTo(std::strlen(S.Name) + 1, 4);

  uint32_t CurOff = static_cast<uint32_t>(HeaderEnd);
  for (const auto &S : Streams) {
    appendU32(Out, CurOff);
    appendU32(Out, static_cast<uint32_t>(S.Data->size()));
    size_t NameLen = std::strlen(S.Name) + 1;
    Out.insert(Out.end(), S.Name, S.Name + NameLen);
    padTo4(Out);
    CurOff += static_cast<uint32_t>(S.Data->size());
  }

  for (const auto &S : Streams)
    Out.insert(Out.end(), S.Data->begin(), S.Data->end());

  return Out;
}

std::vector<uint8_t> WinMDBuilder::serializePE(const WriteOptions &Opts) const {
  std::vector<uint8_t> Meta = serializeMetadata(Opts);

  // Architecture-neutral PE32 DLL layout (verified against midlrt.exe &
  // link.exe /WINMD):
  //   0x000..0x07F : DOS header + stub (e_lfanew = 0x80)
  //   0x080..0x17F : PE signature (4) + COFF header (20) + PE32 OptHeader (224)
  //                  + .text SectionHeader (40) = 288 bytes (ends at 0x1A0)
  //   0x1A0..0x1FF : zero padding to SizeOfHeaders = 0x200
  //   0x200..0x247 : IMAGE_COR20_HEADER (0x48 bytes) at RVA 0x1000
  //   0x248..0x24F : 8-byte alignment pad so BSJB starts at RVA 0x1050
  //   0x250..      : BSJB metadata + optional StrongNameSignature reservation
  constexpr uint32_t SectionAlignment = 0x1000;
  constexpr uint32_t FileAlignment = 0x200;
  constexpr uint32_t SizeOfHeaders = 0x200;
  constexpr uint32_t TextRVA = 0x1000;
  constexpr uint32_t CorHeaderSize = 0x48;
  constexpr uint32_t MetaOffsetInText = 0x50; // 16-byte aligned after 0x48
  constexpr uint32_t MetaRVA = TextRVA + MetaOffsetInText;

  uint32_t TextVirtSize =
      MetaOffsetInText + static_cast<uint32_t>(Meta.size());
  uint32_t SnRVA = 0;
  uint32_t SnSize = Opts.StrongNameSigSize;
  if (Opts.DelaySign && SnSize == 0)
    SnSize = 128; // Standard 1024-bit RSA delay-sign slot
  if (SnSize > 0) {
    TextVirtSize = static_cast<uint32_t>(alignTo(TextVirtSize, 8));
    SnRVA = TextRVA + TextVirtSize;
    TextVirtSize += SnSize;
  }

  uint32_t TextRawSize =
      static_cast<uint32_t>(alignTo(TextVirtSize, FileAlignment));
  uint32_t SizeOfImage =
      TextRVA + static_cast<uint32_t>(alignTo(TextVirtSize, SectionAlignment));

  std::vector<uint8_t> PE(SizeOfHeaders + TextRawSize, 0);

  // 1. DOS Header (64 bytes) + minimal DOS stub.
  PE[0] = 'M';
  PE[1] = 'Z';
  write16le(PE.data() + 2, 0x0090); // e_cblp
  write16le(PE.data() + 4, 0x0003); // e_cp
  write16le(PE.data() + 8, 0x0004); // e_cparhdr
  write16le(PE.data() + 12, 0xFFFF);
  write16le(PE.data() + 16, 0x00B8);
  write16le(PE.data() + 24, 0x0040); // e_lfarlc
  write32le(PE.data() + 0x3C, 0x80); // e_lfanew

  static constexpr uint8_t DosStub[] = {
      0x0E, 0x1F, 0xBA, 0x0E, 0x00, 0xB4, 0x09, 0xCD, 0x21, 0xB8, 0x01, 0x4C,
      0xCD, 0x21, 'T',  'h',  'i',  's',  ' ',  'p',  'r',  'o',  'g',  'r',
      'a',  'm',  ' ',  'c',  'a',  'n',  'n',  'o',  't',  ' ',  'b',  'e',
      ' ',  'r',  'u',  'n',  ' ',  'i',  'n',  ' ',  'D',  'O',  'S',  ' ',
      'm',  'o',  'd',  'e',  '.',  '\r', '\r', '\n', '$',  0x00};
  std::memcpy(PE.data() + 0x40, DosStub, sizeof(DosStub));

  // 2. PE Signature + COFF File Header at 0x80.
  size_t P = 0x80;
  PE[P] = 'P';
  PE[P + 1] = 'E';
  PE[P + 2] = 0;
  PE[P + 3] = 0;
  P += 4;

  write16le(PE.data() + P + 0, 0x014C);        // Machine = IMAGE_FILE_MACHINE_I386
  write16le(PE.data() + P + 2, 1);             // NumberOfSections = 1
  write32le(PE.data() + P + 4, Opts.Timestamp);
  write32le(PE.data() + P + 8, 0);             // PointerToSymbolTable
  write32le(PE.data() + P + 12, 0);            // NumberOfSymbols
  write16le(PE.data() + P + 16, 0x00E0);       // SizeOfOptionalHeader = 224
  write16le(PE.data() + P + 18, 0x2102);       // EXECUTABLE_IMAGE | 32BIT | DLL
  P += 20;

  // 3. PE32 Optional Header (224 bytes).
  write16le(PE.data() + P + 0, 0x010B); // Magic = PE32
  PE[P + 2] = 14;                       // MajorLinkerVersion
  PE[P + 3] = 0;                        // MinorLinkerVersion
  write32le(PE.data() + P + 4, TextRawSize);
  write32le(PE.data() + P + 20, TextRVA); // BaseOfCode
  write32le(PE.data() + P + 24, 0);       // BaseOfData
  write32le(PE.data() + P + 28, 0x00400000u); // ImageBase
  write32le(PE.data() + P + 32, SectionAlignment);
  write32le(PE.data() + P + 36, FileAlignment);
  write16le(PE.data() + P + 40, 6); // MajorOperatingSystemVersion
  write16le(PE.data() + P + 42, 2); // MinorOperatingSystemVersion
  write16le(PE.data() + P + 48, 6); // MajorSubsystemVersion
  write16le(PE.data() + P + 50, 2); // MinorSubsystemVersion
  write32le(PE.data() + P + 56, SizeOfImage);
  write32le(PE.data() + P + 60, SizeOfHeaders);
  write16le(PE.data() + P + 68, 3);      // Subsystem = WINDOWS_CUI
  write16le(PE.data() + P + 70, 0x0540); // DYNAMIC_BASE | NX_COMPAT | NO_SEH
  write32le(PE.data() + P + 72, 0x100000u); // SizeOfStackReserve
  write32le(PE.data() + P + 76, 0x1000u);   // SizeOfStackCommit
  write32le(PE.data() + P + 80, 0x100000u); // SizeOfHeapReserve
  write32le(PE.data() + P + 84, 0x1000u);   // SizeOfHeapCommit
  write32le(PE.data() + P + 92, 16);        // NumberOfRvaAndSizes

  // DataDirectory[14]: COM Descriptor -> IMAGE_COR20_HEADER at RVA 0x1000.
  write32le(PE.data() + P + 96 + 14 * 8, TextRVA);
  write32le(PE.data() + P + 96 + 14 * 8 + 4, CorHeaderSize);
  P += 224;

  // 4. Section Header ".text" (40 bytes).
  std::memcpy(PE.data() + P, ".text\0\0\0", 8);
  write32le(PE.data() + P + 8, TextVirtSize);
  write32le(PE.data() + P + 12, TextRVA);
  write32le(PE.data() + P + 16, TextRawSize);
  write32le(PE.data() + P + 20, SizeOfHeaders);
  write32le(PE.data() + P + 36, 0x40000020u); // CNT_CODE | MEM_READ

  // 5. IMAGE_COR20_HEADER at file offset 0x200 (RVA 0x1000).
  uint8_t *Cor = PE.data() + SizeOfHeaders;
  write32le(Cor + 0, CorHeaderSize); // cb = 0x48
  write16le(Cor + 4, 2);             // MajorRuntimeVersion = 2
  write16le(Cor + 6, 5);             // MinorRuntimeVersion = 5
  write32le(Cor + 8, MetaRVA);       // MetaData.VirtualAddress
  write32le(Cor + 12, static_cast<uint32_t>(Meta.size()));
  uint32_t CorFlags = COMIMAGE_FLAGS_ILONLY;
  if (SnSize > 0 && !Opts.DelaySign)
    CorFlags |= COMIMAGE_FLAGS_STRONGNAMESIGNED;
  write32le(Cor + 16, CorFlags);
  if (SnSize > 0) {
    write32le(Cor + 32, SnRVA);
    write32le(Cor + 36, SnSize);
  }

  // 6. BSJB metadata payload at 0x250.
  std::memcpy(PE.data() + SizeOfHeaders + MetaOffsetInText, Meta.data(),
              Meta.size());

  return PE;
}

//===----------------------------------------------------------------------===//
// WinMD / .cormeta Merger
//===----------------------------------------------------------------------===//

namespace {

struct InputRemap {
  std::vector<uint32_t> AssemblyRef; // 1-based -> new 1-based AssemblyRef
  std::vector<uint32_t> ModuleRef;   // 1-based -> new 1-based ModuleRef
  std::vector<uint32_t> TypeDef;     // 1-based -> new 1-based TypeDef (0 if external/stripped)
  std::vector<uint32_t> TypeDefAsTDR; // 1-based -> TypeDefOrRef coded index (TypeDef or external TypeRef)
  std::vector<bool> IsCanonicalTD;   // 1-based -> true if this input owns TD
  // TypeRef may resolve either to a merged TypeRef OR to a merged TypeDef
  // (when another input defines the referenced type). Store as TypeDefOrRef
  // coded index!
  std::vector<uint32_t> TypeRefAsTDR;
  std::vector<uint32_t> TypeSpec;    // 1-based -> new 1-based TypeSpec
  std::vector<uint32_t> Field;       // 1-based -> new 1-based Field
  std::vector<uint32_t> MethodDef;   // 1-based -> new 1-based MethodDef
  std::vector<uint32_t> Param;       // 1-based -> new 1-based Param
  std::vector<uint32_t> InterfaceImpl;
  std::vector<uint32_t> MemberRef;
  std::vector<uint32_t> StandAloneSig;
  std::vector<uint32_t> Event;
  std::vector<uint32_t> Property;
  std::vector<uint32_t> GenericParam;
  std::vector<uint32_t> MethodSpec;
  std::vector<uint32_t> GenericParamConstraint;

  uint32_t remapTypeDefOrRef(uint32_t OldCoded) const {
    if (OldCoded == 0)
      return 0;
    auto [Tbl, Row] = decodeCodedIndex(CodedIndexKind::TypeDefOrRef, OldCoded);
    if (Tbl == TableId::TypeDef) {
      if (Row < TypeDefAsTDR.size() && TypeDefAsTDR[Row])
        return TypeDefAsTDR[Row];
      if (Row < TypeDef.size() && TypeDef[Row])
        return encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeDef,
                                TypeDef[Row]);
      return 0;
    }
    if (Tbl == TableId::TypeRef && Row < TypeRefAsTDR.size())
      return TypeRefAsTDR[Row];
    if (Tbl == TableId::TypeSpec && Row < TypeSpec.size() && TypeSpec[Row])
      return encodeCodedIndex(CodedIndexKind::TypeDefOrRef, TableId::TypeSpec,
                              TypeSpec[Row]);
    return 0;
  }

  uint32_t remapMemberRefParent(uint32_t OldCoded) const {
    if (OldCoded == 0)
      return 0;
    auto [Tbl, Row] =
        decodeCodedIndex(CodedIndexKind::MemberRefParent, OldCoded);
    if (Tbl == TableId::TypeDef) {
      if (Row < TypeDefAsTDR.size() && TypeDefAsTDR[Row]) {
        auto [NewTbl, NewRow] =
            decodeCodedIndex(CodedIndexKind::TypeDefOrRef, TypeDefAsTDR[Row]);
        return encodeCodedIndex(CodedIndexKind::MemberRefParent, NewTbl, NewRow);
      }
      if (Row < TypeDef.size() && TypeDef[Row])
        return encodeCodedIndex(CodedIndexKind::MemberRefParent, TableId::TypeDef,
                                TypeDef[Row]);
      return 0;
    }
    if (Tbl == TableId::TypeRef && Row < TypeRefAsTDR.size() &&
        TypeRefAsTDR[Row]) {
      auto [NewTbl, NewRow] =
          decodeCodedIndex(CodedIndexKind::TypeDefOrRef, TypeRefAsTDR[Row]);
      return encodeCodedIndex(CodedIndexKind::MemberRefParent, NewTbl, NewRow);
    }
    if (Tbl == TableId::ModuleRef && Row < ModuleRef.size() && ModuleRef[Row])
      return encodeCodedIndex(CodedIndexKind::MemberRefParent,
                              TableId::ModuleRef, ModuleRef[Row]);
    if (Tbl == TableId::MethodDef && Row < MethodDef.size() && MethodDef[Row])
      return encodeCodedIndex(CodedIndexKind::MemberRefParent,
                              TableId::MethodDef, MethodDef[Row]);
    if (Tbl == TableId::TypeSpec && Row < TypeSpec.size() && TypeSpec[Row])
      return encodeCodedIndex(CodedIndexKind::MemberRefParent,
                              TableId::TypeSpec, TypeSpec[Row]);
    return 0;
  }

  uint32_t remapMethodDefOrRef(uint32_t OldCoded) const {
    if (OldCoded == 0)
      return 0;
    auto [Tbl, Row] =
        decodeCodedIndex(CodedIndexKind::MethodDefOrRef, OldCoded);
    if (Tbl == TableId::MethodDef && Row < MethodDef.size() && MethodDef[Row])
      return encodeCodedIndex(CodedIndexKind::MethodDefOrRef,
                              TableId::MethodDef, MethodDef[Row]);
    if (Tbl == TableId::MemberRef && Row < MemberRef.size() && MemberRef[Row])
      return encodeCodedIndex(CodedIndexKind::MethodDefOrRef,
                              TableId::MemberRef, MemberRef[Row]);
    return 0;
  }

  uint32_t remapCustomAttributeType(uint32_t OldCoded) const {
    if (OldCoded == 0)
      return 0;
    auto [Tbl, Row] =
        decodeCodedIndex(CodedIndexKind::CustomAttributeType, OldCoded);
    if (Tbl == TableId::MethodDef && Row < MethodDef.size() && MethodDef[Row])
      return encodeCodedIndex(CodedIndexKind::CustomAttributeType,
                              TableId::MethodDef, MethodDef[Row]);
    if (Tbl == TableId::MemberRef && Row < MemberRef.size() && MemberRef[Row])
      return encodeCodedIndex(CodedIndexKind::CustomAttributeType,
                              TableId::MemberRef, MemberRef[Row]);
    return 0;
  }

  uint32_t remapHasConstant(uint32_t OldCoded) const {
    if (OldCoded == 0)
      return 0;
    auto [Tbl, Row] = decodeCodedIndex(CodedIndexKind::HasConstant, OldCoded);
    if (Tbl == TableId::Field && Row < Field.size() && Field[Row])
      return encodeCodedIndex(CodedIndexKind::HasConstant, TableId::Field,
                              Field[Row]);
    if (Tbl == TableId::Param && Row < Param.size() && Param[Row])
      return encodeCodedIndex(CodedIndexKind::HasConstant, TableId::Param,
                              Param[Row]);
    if (Tbl == TableId::Property && Row < Property.size() && Property[Row])
      return encodeCodedIndex(CodedIndexKind::HasConstant, TableId::Property,
                              Property[Row]);
    return 0;
  }

  uint32_t remapHasFieldMarshal(uint32_t OldCoded) const {
    if (OldCoded == 0)
      return 0;
    auto [Tbl, Row] =
        decodeCodedIndex(CodedIndexKind::HasFieldMarshal, OldCoded);
    if (Tbl == TableId::Field && Row < Field.size() && Field[Row])
      return encodeCodedIndex(CodedIndexKind::HasFieldMarshal, TableId::Field,
                              Field[Row]);
    if (Tbl == TableId::Param && Row < Param.size() && Param[Row])
      return encodeCodedIndex(CodedIndexKind::HasFieldMarshal, TableId::Param,
                              Param[Row]);
    return 0;
  }

  uint32_t remapHasSemantics(uint32_t OldCoded) const {
    if (OldCoded == 0)
      return 0;
    auto [Tbl, Row] = decodeCodedIndex(CodedIndexKind::HasSemantics, OldCoded);
    if (Tbl == TableId::Event && Row < Event.size() && Event[Row])
      return encodeCodedIndex(CodedIndexKind::HasSemantics, TableId::Event,
                              Event[Row]);
    if (Tbl == TableId::Property && Row < Property.size() && Property[Row])
      return encodeCodedIndex(CodedIndexKind::HasSemantics, TableId::Property,
                              Property[Row]);
    return 0;
  }

  uint32_t remapTypeOrMethodDef(uint32_t OldCoded) const {
    if (OldCoded == 0)
      return 0;
    auto [Tbl, Row] =
        decodeCodedIndex(CodedIndexKind::TypeOrMethodDef, OldCoded);
    if (Tbl == TableId::TypeDef && Row < TypeDef.size() && TypeDef[Row])
      return encodeCodedIndex(CodedIndexKind::TypeOrMethodDef, TableId::TypeDef,
                              TypeDef[Row]);
    if (Tbl == TableId::MethodDef && Row < MethodDef.size() && MethodDef[Row])
      return encodeCodedIndex(CodedIndexKind::TypeOrMethodDef,
                              TableId::MethodDef, MethodDef[Row]);
    return 0;
  }

  uint32_t remapHasCustomAttribute(uint32_t OldCoded) const {
    if (OldCoded == 0)
      return 0;
    auto [Tbl, Row] =
        decodeCodedIndex(CodedIndexKind::HasCustomAttribute, OldCoded);
    auto enc = [&](TableId T, uint32_t R) {
      return R ? encodeCodedIndex(CodedIndexKind::HasCustomAttribute, T, R) : 0u;
    };
    switch (Tbl) {
    case TableId::Module:
      return enc(TableId::Module, 1);
    case TableId::Assembly:
      return enc(TableId::Assembly, 1);
    case TableId::AssemblyRef:
      return Row < AssemblyRef.size() ? enc(Tbl, AssemblyRef[Row]) : 0u;
    case TableId::ModuleRef:
      return Row < ModuleRef.size() ? enc(Tbl, ModuleRef[Row]) : 0u;
    case TableId::TypeDef:
      return Row < TypeDef.size() ? enc(Tbl, TypeDef[Row]) : 0u;
    case TableId::TypeRef:
      if (Row < TypeRefAsTDR.size() && TypeRefAsTDR[Row]) {
        auto [NT, NR] =
            decodeCodedIndex(CodedIndexKind::TypeDefOrRef, TypeRefAsTDR[Row]);
        return enc(NT, NR);
      }
      return 0u;
    case TableId::TypeSpec:
      return Row < TypeSpec.size() ? enc(Tbl, TypeSpec[Row]) : 0u;
    case TableId::Field:
      return Row < Field.size() ? enc(Tbl, Field[Row]) : 0u;
    case TableId::MethodDef:
      return Row < MethodDef.size() ? enc(Tbl, MethodDef[Row]) : 0u;
    case TableId::Param:
      return Row < Param.size() ? enc(Tbl, Param[Row]) : 0u;
    case TableId::InterfaceImpl:
      return Row < InterfaceImpl.size() ? enc(Tbl, InterfaceImpl[Row]) : 0u;
    case TableId::MemberRef:
      return Row < MemberRef.size() ? enc(Tbl, MemberRef[Row]) : 0u;
    case TableId::StandAloneSig:
      return Row < StandAloneSig.size() ? enc(Tbl, StandAloneSig[Row]) : 0u;
    case TableId::Event:
      return Row < Event.size() ? enc(Tbl, Event[Row]) : 0u;
    case TableId::Property:
      return Row < Property.size() ? enc(Tbl, Property[Row]) : 0u;
    case TableId::GenericParam:
      return Row < GenericParam.size() ? enc(Tbl, GenericParam[Row]) : 0u;
    case TableId::MethodSpec:
      return Row < MethodSpec.size() ? enc(Tbl, MethodSpec[Row]) : 0u;
    case TableId::GenericParamConstraint:
      return Row < GenericParamConstraint.size()
                 ? enc(Tbl, GenericParamConstraint[Row])
                 : 0u;
    default:
      return 0u;
    }
  }
};

static bool remapTypeSig(ArrayRef<uint8_t> In, size_t &Pos,
                         SmallVectorImpl<uint8_t> &Out,
                         const InputRemap &Map);

static bool remapMethodSigBody(ArrayRef<uint8_t> In, size_t &Pos,
                               SmallVectorImpl<uint8_t> &Out,
                               const InputRemap &Map) {
  if (Pos >= In.size())
    return false;
  uint8_t CC = In[Pos++];
  Out.push_back(CC);
  if (CC & IMAGE_CEE_CS_CALLCONV_GENERIC) {
    uint32_t GenCount = 0;
    if (!decodeCompressedUInt(In, Pos, GenCount))
      return false;
    encodeCompressedUInt(GenCount, Out);
  }
  uint32_t ParamCount = 0;
  if (!decodeCompressedUInt(In, Pos, ParamCount))
    return false;
  encodeCompressedUInt(ParamCount, Out);
  if (!remapTypeSig(In, Pos, Out, Map))
    return false;
  for (uint32_t I = 0; I < ParamCount; ++I) {
    if (Pos < In.size() && In[Pos] == 0x41u) { // SENTINEL
      Out.push_back(In[Pos++]);
    }
    if (!remapTypeSig(In, Pos, Out, Map))
      return false;
  }
  return true;
}

static bool remapTypeSig(ArrayRef<uint8_t> In, size_t &Pos,
                         SmallVectorImpl<uint8_t> &Out,
                         const InputRemap &Map) {
  while (Pos < In.size()) {
    uint8_t Elem = In[Pos++];
    Out.push_back(Elem);
    switch (Elem) {
    case ELEMENT_TYPE_CMOD_REQD:
    case ELEMENT_TYPE_CMOD_OPT: {
      uint32_t Tok = 0;
      if (!decodeCompressedUInt(In, Pos, Tok))
        return false;
      encodeCompressedUInt(Map.remapTypeDefOrRef(Tok), Out);
      continue; // Followed by underlying type
    }
    case ELEMENT_TYPE_PINNED:
    case ELEMENT_TYPE_BYREF:
    case ELEMENT_TYPE_PTR:
    case ELEMENT_TYPE_SZARRAY:
      continue;
    case ELEMENT_TYPE_CLASS:
    case ELEMENT_TYPE_VALUETYPE: {
      uint32_t Tok = 0;
      if (!decodeCompressedUInt(In, Pos, Tok))
        return false;
      encodeCompressedUInt(Map.remapTypeDefOrRef(Tok), Out);
      return true;
    }
    case ELEMENT_TYPE_GENERICINST: {
      if (Pos >= In.size())
        return false;
      uint8_t Kind = In[Pos++];
      Out.push_back(Kind);
      uint32_t Tok = 0;
      if (!decodeCompressedUInt(In, Pos, Tok))
        return false;
      encodeCompressedUInt(Map.remapTypeDefOrRef(Tok), Out);
      uint32_t ArgCount = 0;
      if (!decodeCompressedUInt(In, Pos, ArgCount))
        return false;
      encodeCompressedUInt(ArgCount, Out);
      for (uint32_t I = 0; I < ArgCount; ++I) {
        if (!remapTypeSig(In, Pos, Out, Map))
          return false;
      }
      return true;
    }
    case ELEMENT_TYPE_ARRAY: {
      if (!remapTypeSig(In, Pos, Out, Map))
        return false;
      uint32_t Rank = 0, NumSizes = 0, NumLo = 0;
      if (!decodeCompressedUInt(In, Pos, Rank))
        return false;
      encodeCompressedUInt(Rank, Out);
      if (!decodeCompressedUInt(In, Pos, NumSizes))
        return false;
      encodeCompressedUInt(NumSizes, Out);
      for (uint32_t I = 0; I < NumSizes; ++I) {
        uint32_t Sz = 0;
        if (!decodeCompressedUInt(In, Pos, Sz))
          return false;
        encodeCompressedUInt(Sz, Out);
      }
      if (!decodeCompressedUInt(In, Pos, NumLo))
        return false;
      encodeCompressedUInt(NumLo, Out);
      for (uint32_t I = 0; I < NumLo; ++I) {
        uint32_t Lo = 0;
        if (!decodeCompressedUInt(In, Pos, Lo))
          return false;
        encodeCompressedUInt(Lo, Out);
      }
      return true;
    }
    case ELEMENT_TYPE_VAR:
    case ELEMENT_TYPE_MVAR: {
      uint32_t Idx = 0;
      if (!decodeCompressedUInt(In, Pos, Idx))
        return false;
      encodeCompressedUInt(Idx, Out);
      return true;
    }
    case ELEMENT_TYPE_FNPTR:
      return remapMethodSigBody(In, Pos, Out, Map);
    default:
      // Primitive element types (VOID, BOOLEAN, I1..R8, STRING, OBJECT, I, U,
      // TYPEDBYREF, etc.) have no trailing payload.
      return true;
    }
  }
  return false;
}

static std::vector<uint8_t> remapSignatureBlob(ArrayRef<uint8_t> In,
                                               const InputRemap &Map,
                                               bool IsTypeSpec = false) {
  if (In.empty())
    return {};
  SmallVector<uint8_t, 32> Out;
  size_t Pos = 0;
  bool Ok = false;
  if (IsTypeSpec) {
    Ok = remapTypeSig(In, Pos, Out, Map);
  } else {
    uint8_t Head = In[0];
    uint8_t Kind = Head & 0x0Fu;
    if (Kind == IMAGE_CEE_CS_CALLCONV_FIELD) {
      Out.push_back(In[Pos++]);
      Ok = remapTypeSig(In, Pos, Out, Map);
    } else if (Kind == IMAGE_CEE_CS_CALLCONV_PROPERTY) {
      Out.push_back(In[Pos++]);
      uint32_t ParamCount = 0;
      Ok = decodeCompressedUInt(In, Pos, ParamCount);
      if (Ok) {
        encodeCompressedUInt(ParamCount, Out);
        Ok = remapTypeSig(In, Pos, Out, Map);
        for (uint32_t I = 0; Ok && I < ParamCount; ++I)
          Ok = remapTypeSig(In, Pos, Out, Map);
      }
    } else if (Kind == IMAGE_CEE_CS_CALLCONV_GENERICINST) {
      Out.push_back(In[Pos++]);
      uint32_t ArgCount = 0;
      Ok = decodeCompressedUInt(In, Pos, ArgCount);
      if (Ok) {
        encodeCompressedUInt(ArgCount, Out);
        for (uint32_t I = 0; Ok && I < ArgCount; ++I)
          Ok = remapTypeSig(In, Pos, Out, Map);
      }
    } else if (Kind == IMAGE_CEE_CS_CALLCONV_LOCAL_SIG) {
      Out.push_back(In[Pos++]);
      uint32_t LocalCount = 0;
      Ok = decodeCompressedUInt(In, Pos, LocalCount);
      if (Ok) {
        encodeCompressedUInt(LocalCount, Out);
        for (uint32_t I = 0; Ok && I < LocalCount; ++I)
          Ok = remapTypeSig(In, Pos, Out, Map);
      }
    } else {
      Ok = remapMethodSigBody(In, Pos, Out, Map);
    }
  }
  if (!Ok)
    return std::vector<uint8_t>(In.begin(), In.end());
  // Preserve any trailing unconsumed bytes verbatim.
  if (Pos < In.size())
    Out.append(In.begin() + Pos, In.end());
  return std::vector<uint8_t>(Out.begin(), Out.end());
}

static bool matchesNamespaceFilter(StringRef NS, StringRef Filter) {
  if (Filter.empty())
    return true;
  if (NS == Filter)
    return true;
  return NS.starts_with(Filter) && NS.size() > Filter.size() &&
         NS[Filter.size()] == '.';
}

static StringRef getCustomAttributeName(const WinMDFile &In,
                                        const CustomAttributeRow &CA) {
  auto [CTbl, CRow] =
      decodeCodedIndex(CodedIndexKind::CustomAttributeType, CA.Type);
  if (CTbl == TableId::MemberRef && CRow >= 1 &&
      CRow <= In.Tables.MemberRefs.size()) {
    const auto &MR = In.Tables.MemberRefs[CRow - 1];
    auto [PTbl, PRow] =
        decodeCodedIndex(CodedIndexKind::MemberRefParent, MR.Class);
    if (PTbl == TableId::TypeRef && PRow >= 1 &&
        PRow <= In.Tables.TypeRefs.size())
      return In.getString(In.Tables.TypeRefs[PRow - 1].TypeName);
    if (PTbl == TableId::TypeDef && PRow >= 1 &&
        PRow <= In.Tables.TypeDefs.size())
      return In.getString(In.Tables.TypeDefs[PRow - 1].TypeName);
  }
  return "";
}

static std::string readFirstSerStringFromCABlob(ArrayRef<uint8_t> Blob) {
  if (Blob.size() < 3 || Blob[0] != 0x01 || Blob[1] != 0x00)
    return "";
  size_t Pos = 2;
  uint32_t Len = 0;
  if (!decodeCompressedUInt(Blob, Pos, Len) || Pos + Len > Blob.size())
    return "";
  return std::string(reinterpret_cast<const char *>(Blob.data() + Pos), Len);
}

static std::string lookupExternalPartition(
    StringRef NS, const StringMap<std::string> &ExternalPartitions) {
  if (auto It = ExternalPartitions.find(NS); It != ExternalPartitions.end())
    return It->second;
  // Try progressively shorter dot-prefixes.
  StringRef Cur = NS;
  while (true) {
    size_t Dot = Cur.rfind('.');
    if (Dot == StringRef::npos)
      break;
    Cur = Cur.slice(0, Dot);
    if (auto It = ExternalPartitions.find(Cur); It != ExternalPartitions.end())
      return It->second;
  }
  return "";
}

} // namespace

Expected<std::vector<uint8_t>>
llvm::object::winmd::mergeWinMD(ArrayRef<ArrayRef<uint8_t>> MetadataBlobs,
                                const MergeOptions &Opts) {
  if (MetadataBlobs.empty())
    return makeWinMDError("no metadata blobs provided to mergeWinMD");

  std::vector<WinMDFile> Inputs;
  Inputs.reserve(MetadataBlobs.size());
  for (ArrayRef<uint8_t> Blob : MetadataBlobs) {
    auto Parsed = parseWinMD(Blob);
    if (!Parsed)
      return Parsed.takeError();
    Inputs.push_back(std::move(*Parsed));
  }

  std::string AsmName = Opts.AssemblyName;
  if (AsmName.empty() && !Inputs[0].Tables.Assemblies.empty())
    AsmName = Inputs[0].getString(Inputs[0].Tables.Assemblies[0].Name).str();
  if (AsmName.empty())
    AsmName = "Merged";

  WinMDBuilder Builder;
  Builder.setModule(AsmName + ".winmd");
  Builder.setAssembly(AsmName, Opts.MajorVersion, Opts.MinorVersion,
                      Opts.BuildNumber, Opts.RevisionNumber, Opts.AssemblyFlags,
                      Opts.PublicKey);

  // Identify internal types (and their exclusiveto interfaces) if RemoveInternal
  // is enabled.
  std::set<std::pair<std::string, std::string>> StrippedTypes;
  if (Opts.RemoveInternal) {
    std::set<std::string> StrippedFullNames;
    for (const auto &In : Inputs) {
      for (const auto &CA : In.Tables.CustomAttributes) {
        auto [PTbl, PRow] =
            decodeCodedIndex(CodedIndexKind::HasCustomAttribute, CA.Parent);
        if (PTbl != TableId::TypeDef || PRow < 1 ||
            PRow > In.Tables.TypeDefs.size())
          continue;
        if (getCustomAttributeName(In, CA) == "InternalAttribute") {
          const auto &TDR = In.Tables.TypeDefs[PRow - 1];
          StringRef NS = In.getString(TDR.TypeNamespace);
          StringRef Name = In.getString(TDR.TypeName);
          StrippedTypes.insert({NS.str(), Name.str()});
          StrippedFullNames.insert(
              NS.empty() ? Name.str() : (NS + "." + Name).str());
        }
      }
    }
    // Also strip exclusiveto interfaces belonging to any stripped runtimeclass.
    if (!StrippedFullNames.empty()) {
      for (const auto &In : Inputs) {
        for (const auto &CA : In.Tables.CustomAttributes) {
          auto [PTbl, PRow] =
              decodeCodedIndex(CodedIndexKind::HasCustomAttribute, CA.Parent);
          if (PTbl != TableId::TypeDef || PRow < 1 ||
              PRow > In.Tables.TypeDefs.size())
            continue;
          if (getCustomAttributeName(In, CA) == "ExclusiveToAttribute") {
            std::string Target = readFirstSerStringFromCABlob(In.getBlob(CA.Value));
            if (StrippedFullNames.count(Target)) {
              const auto &TDR = In.Tables.TypeDefs[PRow - 1];
              StrippedTypes.insert({In.getString(TDR.TypeNamespace).str(),
                                    In.getString(TDR.TypeName).str()});
            }
          }
        }
      }
    }
  }

  std::vector<InputRemap> Maps(Inputs.size());
  for (size_t I = 0; I < Inputs.size(); ++I) {
    const auto &T = Inputs[I].Tables;
    Maps[I].AssemblyRef.assign(T.AssemblyRefs.size() + 1, 0);
    Maps[I].ModuleRef.assign(T.ModuleRefs.size() + 1, 0);
    Maps[I].TypeDef.assign(T.TypeDefs.size() + 1, 0);
    Maps[I].TypeDefAsTDR.assign(T.TypeDefs.size() + 1, 0);
    Maps[I].IsCanonicalTD.assign(T.TypeDefs.size() + 1, false);
    Maps[I].TypeRefAsTDR.assign(T.TypeRefs.size() + 1, 0);
    Maps[I].TypeSpec.assign(T.TypeSpecs.size() + 1, 0);
    Maps[I].Field.assign(T.Fields.size() + 1, 0);
    Maps[I].MethodDef.assign(T.MethodDefs.size() + 1, 0);
    Maps[I].Param.assign(T.Params.size() + 1, 0);
    Maps[I].InterfaceImpl.assign(T.InterfaceImpls.size() + 1, 0);
    Maps[I].MemberRef.assign(T.MemberRefs.size() + 1, 0);
    Maps[I].StandAloneSig.assign(T.StandAloneSigs.size() + 1, 0);
    Maps[I].Event.assign(T.Events.size() + 1, 0);
    Maps[I].Property.assign(T.Properties.size() + 1, 0);
    Maps[I].GenericParam.assign(T.GenericParams.size() + 1, 0);
    Maps[I].MethodSpec.assign(T.MethodSpecs.size() + 1, 0);
    Maps[I].GenericParamConstraint.assign(
        T.GenericParamConstraints.size() + 1, 0);
  }

  // Pass 1: Merge AssemblyRef & ModuleRef.
  for (size_t I = 0; I < Inputs.size(); ++I) {
    const auto &In = Inputs[I];
    for (size_t R = 0; R < In.Tables.AssemblyRefs.size(); ++R) {
      const auto &AR = In.Tables.AssemblyRefs[R];
      Maps[I].AssemblyRef[R + 1] = Builder.addAssemblyRef(
          In.getString(AR.Name), AR.MajorVersion, AR.MinorVersion,
          AR.BuildNumber, AR.RevisionNumber, AR.Flags,
          In.getBlob(AR.PublicKeyOrToken), In.getString(AR.Culture),
          In.getBlob(AR.HashValue));
    }
    for (size_t R = 0; R < In.Tables.ModuleRefs.size(); ++R) {
      Maps[I].ModuleRef[R + 1] =
          Builder.addModuleRef(In.getString(In.Tables.ModuleRefs[R].Name));
    }
  }

  // Pass 2: Pre-assign output TypeDef row numbers so forward/cross-module
  // references in TypeRef, TypeSpec, Extends, and Signatures know exact IDs.
  // Output TypeDef row 1 is always "<Module>".
  std::map<std::pair<std::string, std::string>, uint32_t> DefinedTypes;
  std::set<std::pair<std::string, std::string>> AllSeenTypes;
  struct PendingTypeDef {
    size_t InputIdx;
    uint32_t OldTD; // 1-based
  };
  std::vector<PendingTypeDef> CanonicalTypeDefs;
  uint32_t NextTD = 2;

  for (size_t I = 0; I < Inputs.size(); ++I) {
    const auto &In = Inputs[I];
    for (uint32_t TD = 1; TD <= In.Tables.TypeDefs.size(); ++TD) {
      const auto &Row = In.Tables.TypeDefs[TD - 1];
      StringRef NS = In.getString(Row.TypeNamespace);
      StringRef Name = In.getString(Row.TypeName);
      if (NS.empty() && Name == "<Module>") {
        Maps[I].TypeDef[TD] = 1;
        Maps[I].TypeDefAsTDR[TD] = encodeCodedIndex(
            CodedIndexKind::TypeDefOrRef, TableId::TypeDef, 1);
        Maps[I].IsCanonicalTD[TD] = (I == 0);
        continue;
      }

      auto Key = std::make_pair(NS.str(), Name.str());
      if (Opts.RejectDuplicateTypes && !AllSeenTypes.insert(Key).second) {
        return makeWinMDError("duplicate type definition '" +
                              (NS.empty() ? Name.str() : (NS + "." + Name).str()) +
                              "'");
      }

      if (StrippedTypes.count(Key)) {
        Maps[I].TypeDef[TD] = 0;
        Maps[I].TypeDefAsTDR[TD] = 0;
        Maps[I].IsCanonicalTD[TD] = false;
        continue;
      }

      if (!matchesNamespaceFilter(NS, Opts.NamespaceFilter)) {
        // Type belongs to another output partition: map references to an
        // external TypeRef targeting that partition's AssemblyRef.
        std::string TargetPart =
            lookupExternalPartition(NS, Opts.ExternalPartitions);
        if (TargetPart.empty())
          TargetPart = NS.str();
        uint32_t PartAR = Builder.addAssemblyRef(
            TargetPart, 255, 255, 255, 255, afContentType_WindowsRuntime);
        uint32_t Scope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                          TableId::AssemblyRef, PartAR);
        uint32_t ExtTR = Builder.addTypeRef(Scope, NS, Name);
        Maps[I].TypeDef[TD] = 0;
        Maps[I].TypeDefAsTDR[TD] = encodeCodedIndex(
            CodedIndexKind::TypeDefOrRef, TableId::TypeRef, ExtTR);
        Maps[I].IsCanonicalTD[TD] = false;
        continue;
      }

      auto It = DefinedTypes.find(Key);
      if (It != DefinedTypes.end()) {
        Maps[I].TypeDef[TD] = It->second;
        Maps[I].TypeDefAsTDR[TD] = encodeCodedIndex(
            CodedIndexKind::TypeDefOrRef, TableId::TypeDef, It->second);
        Maps[I].IsCanonicalTD[TD] = false;
      } else {
        uint32_t Assigned = NextTD++;
        DefinedTypes[Key] = Assigned;
        Maps[I].TypeDef[TD] = Assigned;
        Maps[I].TypeDefAsTDR[TD] = encodeCodedIndex(
            CodedIndexKind::TypeDefOrRef, TableId::TypeDef, Assigned);
        Maps[I].IsCanonicalTD[TD] = true;
        CanonicalTypeDefs.push_back({I, TD});
      }
    }
  }

  // Pass 3: Merge TypeRefs (two sub-passes to handle nested TypeRefs whose
  // ResolutionScope is another TypeRef).
  for (size_t I = 0; I < Inputs.size(); ++I) {
    const auto &In = Inputs[I];
    for (int SubPass = 0; SubPass < 2; ++SubPass) {
      for (uint32_t TR = 1; TR <= In.Tables.TypeRefs.size(); ++TR) {
        if (Maps[I].TypeRefAsTDR[TR] != 0)
          continue;
        const auto &Row = In.Tables.TypeRefs[TR - 1];
        auto [ScopeTbl, ScopeRow] = decodeCodedIndex(
            CodedIndexKind::ResolutionScope, Row.ResolutionScope);
        if (SubPass == 0 && ScopeTbl == TableId::TypeRef)
          continue;

        StringRef NS = In.getString(Row.TypeNamespace);
        StringRef Name = In.getString(Row.TypeName);

        // If this non-mscorlib TypeRef targets a type defined in the merged
        // output assembly, resolve it directly to the local TypeDef!
        bool IsMscorlib = false;
        if (ScopeTbl == TableId::AssemblyRef && ScopeRow >= 1 &&
            ScopeRow <= In.Tables.AssemblyRefs.size()) {
          StringRef RefAsm =
              In.getString(In.Tables.AssemblyRefs[ScopeRow - 1].Name);
          if (RefAsm.equals_insensitive("mscorlib"))
            IsMscorlib = true;
        }
        if (!IsMscorlib) {
          auto It = DefinedTypes.find({NS.str(), Name.str()});
          if (It != DefinedTypes.end()) {
            Maps[I].TypeRefAsTDR[TR] = encodeCodedIndex(
                CodedIndexKind::TypeDefOrRef, TableId::TypeDef, It->second);
            continue;
          }
        }

        // If this TypeRef targets another partition in a multi-partition merge,
        // redirect its ResolutionScope to that partition's AssemblyRef.
        uint32_t NewScope = 0;
        std::string ExtPart =
            !IsMscorlib ? lookupExternalPartition(NS, Opts.ExternalPartitions)
                        : "";
        if (!ExtPart.empty() && !StringRef(ExtPart).equals_insensitive(AsmName)) {
          uint32_t PartAR = Builder.addAssemblyRef(
              ExtPart, 255, 255, 255, 255, afContentType_WindowsRuntime);
          NewScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                      TableId::AssemblyRef, PartAR);
        } else if (ScopeTbl == TableId::Module) {
          NewScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                      TableId::Module, 1);
        } else if (ScopeTbl == TableId::ModuleRef &&
                   ScopeRow < Maps[I].ModuleRef.size()) {
          NewScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                      TableId::ModuleRef,
                                      Maps[I].ModuleRef[ScopeRow]);
        } else if (ScopeTbl == TableId::AssemblyRef &&
                   ScopeRow < Maps[I].AssemblyRef.size()) {
          NewScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                      TableId::AssemblyRef,
                                      Maps[I].AssemblyRef[ScopeRow]);
        } else if (ScopeTbl == TableId::TypeRef &&
                   ScopeRow < Maps[I].TypeRefAsTDR.size() &&
                   Maps[I].TypeRefAsTDR[ScopeRow]) {
          auto [NT, NR] = decodeCodedIndex(CodedIndexKind::TypeDefOrRef,
                                           Maps[I].TypeRefAsTDR[ScopeRow]);
          if (NT == TableId::TypeRef)
            NewScope = encodeCodedIndex(CodedIndexKind::ResolutionScope,
                                        TableId::TypeRef, NR);
        }
        uint32_t NewTR = Builder.addTypeRef(NewScope, NS, Name);
        Maps[I].TypeRefAsTDR[TR] = encodeCodedIndex(
            CodedIndexKind::TypeDefOrRef, TableId::TypeRef, NewTR);
      }
    }
  }

  // Pass 4: Merge TypeSpecs (remapping TypeDefOrRef tokens inside signatures).
  for (size_t I = 0; I < Inputs.size(); ++I) {
    const auto &In = Inputs[I];
    for (uint32_t TS = 1; TS <= In.Tables.TypeSpecs.size(); ++TS) {
      auto RemappedSig = remapSignatureBlob(
          In.getBlob(In.Tables.TypeSpecs[TS - 1].Signature), Maps[I],
          /*IsTypeSpec=*/true);
      Maps[I].TypeSpec[TS] = Builder.addTypeSpec(RemappedSig);
    }
  }

  // Pass 5: Emit TypeDefs (starting with <Module>), along with each canonical
  // TypeDef's contiguous Fields, MethodDefs, and Params.
  Builder.addTypeDef(0, "", "<Module>", 0);
  for (const PendingTypeDef &P : CanonicalTypeDefs) {
    const auto &In = Inputs[P.InputIdx];
    auto &Map = Maps[P.InputIdx];
    const auto &TDRow = In.Tables.TypeDefs[P.OldTD - 1];

    uint32_t NewExtends = Map.remapTypeDefOrRef(TDRow.Extends);
    Builder.addTypeDef(TDRow.Flags, In.getString(TDRow.TypeNamespace),
                       In.getString(TDRow.TypeName), NewExtends);

    auto [FBegin, FEnd] = In.getFieldRange(P.OldTD);
    for (uint32_t RawF = FBegin; RawF < FEnd; ++RawF) {
      uint32_t OldF = In.resolveFieldIndex(RawF);
      if (OldF == 0 || OldF > In.Tables.Fields.size())
        continue;
      const auto &FR = In.Tables.Fields[OldF - 1];
      auto RemappedSig = remapSignatureBlob(In.getBlob(FR.Signature), Map);
      Map.Field[OldF] =
          Builder.addField(FR.Flags, In.getString(FR.Name), RemappedSig);
    }

    auto [MBegin, MEnd] = In.getMethodRange(P.OldTD);
    for (uint32_t RawM = MBegin; RawM < MEnd; ++RawM) {
      uint32_t OldM = In.resolveMethodIndex(RawM);
      if (OldM == 0 || OldM > In.Tables.MethodDefs.size())
        continue;
      const auto &MR = In.Tables.MethodDefs[OldM - 1];
      auto RemappedSig = remapSignatureBlob(In.getBlob(MR.Signature), Map);
      Map.MethodDef[OldM] = Builder.addMethodDef(
          MR.RVA, MR.ImplFlags, MR.Flags, In.getString(MR.Name), RemappedSig);

      auto [PBegin, PEnd] = In.getParamRange(OldM);
      for (uint32_t RawP = PBegin; RawP < PEnd; ++RawP) {
        uint32_t OldP = In.resolveParamIndex(RawP);
        if (OldP == 0 || OldP > In.Tables.Params.size())
          continue;
        const auto &PR = In.Tables.Params[OldP - 1];
        Map.Param[OldP] =
            Builder.addParam(PR.Flags, PR.Sequence, In.getString(PR.Name));
      }
    }
  }

  // Pass 6: Merge remaining tables.
  for (size_t I = 0; I < Inputs.size(); ++I) {
    const auto &In = Inputs[I];
    auto &Map = Maps[I];

    for (uint32_t R = 1; R <= In.Tables.InterfaceImpls.size(); ++R) {
      const auto &Row = In.Tables.InterfaceImpls[R - 1];
      if (Row.Class >= Map.IsCanonicalTD.size() || !Map.IsCanonicalTD[Row.Class])
        continue;
      uint32_t NewItf = Map.remapTypeDefOrRef(Row.Interface);
      if (NewItf)
        Map.InterfaceImpl[R] =
            Builder.addInterfaceImpl(Map.TypeDef[Row.Class], NewItf);
    }

    for (uint32_t R = 1; R <= In.Tables.MemberRefs.size(); ++R) {
      const auto &Row = In.Tables.MemberRefs[R - 1];
      uint32_t NewClass = Map.remapMemberRefParent(Row.Class);
      if (!NewClass)
        continue;
      auto RemappedSig = remapSignatureBlob(In.getBlob(Row.Signature), Map);
      Map.MemberRef[R] =
          Builder.addMemberRef(NewClass, In.getString(Row.Name), RemappedSig);
    }

    for (uint32_t R = 1; R <= In.Tables.StandAloneSigs.size(); ++R) {
      auto RemappedSig = remapSignatureBlob(
          In.getBlob(In.Tables.StandAloneSigs[R - 1].Signature), Map);
      Map.StandAloneSig[R] = Builder.addStandAloneSig(RemappedSig);
    }

    for (uint32_t EM = 1; EM <= In.Tables.EventMaps.size(); ++EM) {
      const auto &Row = In.Tables.EventMaps[EM - 1];
      if (Row.Parent >= Map.IsCanonicalTD.size() ||
          !Map.IsCanonicalTD[Row.Parent])
        continue;
      uint32_t StartIdx =
          static_cast<uint32_t>(Builder.getTables().Events.size() + 1);
      auto [EBegin, EEnd] = In.getEventRange(EM);
      if (EBegin < EEnd) {
        Builder.addEventMap(Map.TypeDef[Row.Parent], StartIdx);
        for (uint32_t RawE = EBegin; RawE < EEnd; ++RawE) {
          uint32_t OldE = In.resolveEventIndex(RawE);
          if (OldE == 0 || OldE > In.Tables.Events.size())
            continue;
          const auto &ER = In.Tables.Events[OldE - 1];
          Map.Event[OldE] = Builder.addEvent(
              ER.EventFlags, In.getString(ER.Name),
              Map.remapTypeDefOrRef(ER.EventType));
        }
      }
    }

    for (uint32_t PM = 1; PM <= In.Tables.PropertyMaps.size(); ++PM) {
      const auto &Row = In.Tables.PropertyMaps[PM - 1];
      if (Row.Parent >= Map.IsCanonicalTD.size() ||
          !Map.IsCanonicalTD[Row.Parent])
        continue;
      uint32_t StartIdx =
          static_cast<uint32_t>(Builder.getTables().Properties.size() + 1);
      auto [PBegin, PEnd] = In.getPropertyRange(PM);
      if (PBegin < PEnd) {
        Builder.addPropertyMap(Map.TypeDef[Row.Parent], StartIdx);
        for (uint32_t RawP = PBegin; RawP < PEnd; ++RawP) {
          uint32_t OldP = In.resolvePropertyIndex(RawP);
          if (OldP == 0 || OldP > In.Tables.Properties.size())
            continue;
          const auto &PR = In.Tables.Properties[OldP - 1];
          auto RemappedSig = remapSignatureBlob(In.getBlob(PR.Type), Map);
          Map.Property[OldP] =
              Builder.addProperty(PR.Flags, In.getString(PR.Name), RemappedSig);
        }
      }
    }

    for (const auto &Row : In.Tables.MethodSemantics) {
      if (Row.Method >= Map.MethodDef.size() || !Map.MethodDef[Row.Method])
        continue;
      uint32_t NewAssoc = Map.remapHasSemantics(Row.Association);
      if (NewAssoc)
        Builder.addMethodSemantics(Row.Semantics, Map.MethodDef[Row.Method],
                                   NewAssoc);
    }

    for (const auto &Row : In.Tables.MethodImpls) {
      if (Row.Class >= Map.IsCanonicalTD.size() || !Map.IsCanonicalTD[Row.Class])
        continue;
      uint32_t NewBody = Map.remapMethodDefOrRef(Row.MethodBody);
      uint32_t NewDecl = Map.remapMethodDefOrRef(Row.MethodDeclaration);
      if (NewBody && NewDecl)
        Builder.addMethodImpl(Map.TypeDef[Row.Class], NewBody, NewDecl);
    }

    for (const auto &Row : In.Tables.Constants) {
      uint32_t NewParent = Map.remapHasConstant(Row.Parent);
      if (NewParent)
        Builder.addConstant(Row.Type, NewParent, In.getBlob(Row.Value));
    }

    for (const auto &Row : In.Tables.FieldMarshals) {
      uint32_t NewParent = Map.remapHasFieldMarshal(Row.Parent);
      if (NewParent)
        Builder.addFieldMarshal(NewParent, In.getBlob(Row.NativeType));
    }

    for (const auto &Row : In.Tables.ClassLayouts) {
      if (Row.Parent < Map.IsCanonicalTD.size() && Map.IsCanonicalTD[Row.Parent])
        Builder.addClassLayout(Row.PackingSize, Row.ClassSize,
                               Map.TypeDef[Row.Parent]);
    }

    for (const auto &Row : In.Tables.FieldLayouts) {
      if (Row.Field < Map.Field.size() && Map.Field[Row.Field])
        Builder.addFieldLayout(Row.Offset, Map.Field[Row.Field]);
    }

    for (const auto &Row : In.Tables.FieldRVAs) {
      if (Row.Field < Map.Field.size() && Map.Field[Row.Field])
        Builder.addFieldRVA(Row.RVA, Map.Field[Row.Field]);
    }

    for (const auto &Row : In.Tables.NestedClasses) {
      if (Row.NestedClass < Map.IsCanonicalTD.size() &&
          Map.IsCanonicalTD[Row.NestedClass] &&
          Row.EnclosingClass < Map.TypeDef.size() &&
          Map.TypeDef[Row.EnclosingClass])
        Builder.addNestedClass(Map.TypeDef[Row.NestedClass],
                               Map.TypeDef[Row.EnclosingClass]);
    }

    for (uint32_t R = 1; R <= In.Tables.GenericParams.size(); ++R) {
      const auto &Row = In.Tables.GenericParams[R - 1];
      uint32_t NewOwner = Map.remapTypeOrMethodDef(Row.Owner);
      if (NewOwner)
        Map.GenericParam[R] = Builder.addGenericParam(
            Row.Number, Row.Flags, NewOwner, In.getString(Row.Name));
    }

    for (uint32_t R = 1; R <= In.Tables.MethodSpecs.size(); ++R) {
      const auto &Row = In.Tables.MethodSpecs[R - 1];
      uint32_t NewMethod = Map.remapMethodDefOrRef(Row.Method);
      if (!NewMethod)
        continue;
      auto RemappedInst = remapSignatureBlob(In.getBlob(Row.Instantiation), Map);
      Map.MethodSpec[R] = Builder.addMethodSpec(NewMethod, RemappedInst);
    }

    for (uint32_t R = 1; R <= In.Tables.GenericParamConstraints.size(); ++R) {
      const auto &Row = In.Tables.GenericParamConstraints[R - 1];
      if (Row.Owner < Map.GenericParam.size() && Map.GenericParam[Row.Owner]) {
        uint32_t NewC = Map.remapTypeDefOrRef(Row.Constraint);
        if (NewC)
          Map.GenericParamConstraint[R] =
              Builder.addGenericParamConstraint(Map.GenericParam[Row.Owner], NewC);
      }
    }

    for (const auto &Row : In.Tables.CustomAttributes) {
      auto [PTbl, PRow] =
          decodeCodedIndex(CodedIndexKind::HasCustomAttribute, Row.Parent);
      if (PTbl == TableId::TypeDef &&
          (PRow >= Map.IsCanonicalTD.size() || !Map.IsCanonicalTD[PRow]))
        continue;
      uint32_t NewParent = Map.remapHasCustomAttribute(Row.Parent);
      uint32_t NewType = Map.remapCustomAttributeType(Row.Type);
      if (NewParent && NewType)
        Builder.addCustomAttribute(NewParent, NewType, In.getBlob(Row.Value));
    }
  }

  return Builder.serializePE(Opts.WriteOpts);
}

std::vector<ValidationError> llvm::object::winmd::validateWinMDReferences(
    const WinMDFile &File, ArrayRef<const WinMDFile *> ExternalRefs,
    bool Partial) {
  std::set<std::pair<std::string, std::string>> KnownTypes;
  std::set<std::string> KnownNamespaces;

  auto indexFile = [&](const WinMDFile &F) {
    for (const auto &TD : F.Tables.TypeDefs) {
      StringRef NS = F.getString(TD.TypeNamespace);
      StringRef Name = F.getString(TD.TypeName);
      if (Name == "<Module>")
        continue;
      KnownTypes.insert({NS.str(), Name.str()});
      if (!NS.empty())
        KnownNamespaces.insert(NS.str());
    }
  };

  indexFile(File);
  for (const WinMDFile *Ext : ExternalRefs)
    if (Ext)
      indexFile(*Ext);

  auto isBuiltinSystemType = [](StringRef NS, StringRef Name) -> bool {
    if (NS != "System")
      return false;
    return Name == "Object" || Name == "ValueType" || Name == "Enum" ||
           Name == "MulticastDelegate" || Name == "Delegate" ||
           Name == "Type" || Name == "Guid" || Name == "Attribute" ||
           Name == "FlagsAttribute" || Name == "IntPtr" || Name == "UIntPtr" ||
           Name == "Void" || Name == "String" || Name == "Boolean" ||
           Name == "Byte" || Name == "SByte" || Name == "Int16" ||
           Name == "UInt16" || Name == "Int32" || Name == "UInt32" ||
           Name == "Int64" || Name == "UInt64" || Name == "Single" ||
           Name == "Double" || Name == "Char";
  };

  auto isBuiltinWinRTMetadataAttr = [](StringRef NS, StringRef Name) -> bool {
    return NS == "Windows.Foundation.Metadata" &&
           (Name == "VersionAttribute" || Name == "GuidAttribute" ||
            Name == "ExclusiveToAttribute" || Name == "DefaultAttribute" ||
            Name == "ActivatableAttribute" || Name == "StaticAttribute" ||
            Name == "ThreadingAttribute" || Name == "ThreadingModel" ||
            Name == "MarshalingBehaviorAttribute" ||
            Name == "MarshalingType" || Name == "OverloadAttribute" ||
            Name == "DefaultOverloadAttribute" ||
            Name == "ApiContractAttribute" ||
            Name == "ContractVersionAttribute" ||
            Name == "InternalAttribute" || Name == "ComposableAttribute" ||
            Name == "ProtectedAttribute" || Name == "OverridableAttribute" ||
            Name == "WebHostHiddenAttribute" ||
            Name == "MuseAttribute" || Name == "DualApiPartitionAttribute" ||
            Name == "DeprecatedAttribute" || Name == "LengthIsAttribute" ||
            Name == "HasVariantAttribute" || Name == "RangeAttribute");
  };

  std::vector<ValidationError> Errors;
  for (const auto &TR : File.Tables.TypeRefs) {
    StringRef NS = File.getString(TR.TypeNamespace);
    StringRef Name = File.getString(TR.TypeName);
    if (Name.empty())
      continue;

    std::string ScopeName;
    auto [ScopeTbl, ScopeRow] =
        decodeCodedIndex(CodedIndexKind::ResolutionScope, TR.ResolutionScope);
    if (ScopeTbl == TableId::AssemblyRef && ScopeRow >= 1 &&
        ScopeRow <= File.Tables.AssemblyRefs.size())
      ScopeName = File.getString(File.Tables.AssemblyRefs[ScopeRow - 1].Name).str();

    if (isBuiltinSystemType(NS, Name))
      continue;
    if (KnownTypes.count({NS.str(), Name.str()}))
      continue;
    // Allow well-known Windows.Foundation.Metadata attributes when no
    // Windows.winmd was loaded into ExternalRefs (e.g., standalone builds).
    if (KnownNamespaces.count("Windows.Foundation.Metadata") == 0 &&
        isBuiltinWinRTMetadataAttr(NS, Name))
      continue;
    // Also allow Windows.Foundation.EventRegistrationToken if Windows.Foundation
    // was not loaded into ExternalRefs and Partial is enabled.
    if (Partial && !KnownNamespaces.count(NS.str())) {
      // Check if any loaded namespace shares a root with NS.
      bool HasLoadedPrefix = false;
      for (const auto &KNS : KnownNamespaces) {
        if (KNS == NS ||
            (NS.starts_with(KNS) && NS.size() > KNS.size() &&
             NS[KNS.size()] == '.')) {
          HasLoadedPrefix = true;
          break;
        }
      }
      if (!HasLoadedPrefix)
        continue;
    }

    Errors.push_back({NS.str(), Name.str(), ScopeName});
  }
  return Errors;
}
