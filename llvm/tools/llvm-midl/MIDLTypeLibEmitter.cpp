//===- MIDLTypeLibEmitter.cpp - Pure C++ MSFT v2 .tlb binary emitter ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MIDLAST.h"

#include "llvm/ADT/StringMap.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cctype>
#include <cstring>

using namespace llvm;
using namespace llvm::midl;
using namespace llvm::support::endian;

namespace {

// MSFT v2 TypeKind values (matching OLE Automation TYPEKIND).
enum TKind : uint32_t {
  TKIND_ENUM = 0,
  TKIND_RECORD = 1,
  TKIND_MODULE = 2,
  TKIND_INTERFACE = 3,
  TKIND_DISPATCH = 4,
  TKIND_COCLASS = 5,
  TKIND_ALIAS = 6,
  TKIND_UNION = 7,
};

// Standard OLE Automation VARENUM (VT_*) codes.
enum VarType : uint16_t {
  VT_EMPTY = 0,
  VT_I2 = 2,
  VT_I4 = 3,
  VT_R4 = 4,
  VT_R8 = 5,
  VT_CY = 6,
  VT_DATE = 7,
  VT_BSTR = 8,
  VT_DISPATCH = 9,
  VT_ERROR = 10,
  VT_BOOL = 11,
  VT_VARIANT = 12,
  VT_UNKNOWN = 13,
  VT_I1 = 16,
  VT_UI1 = 17,
  VT_UI2 = 18,
  VT_UI4 = 19,
  VT_I8 = 20,
  VT_UI8 = 21,
  VT_INT = 22,
  VT_UINT = 23,
  VT_VOID = 24,
  VT_HRESULT = 25,
  VT_PTR = 26,
  VT_SAFEARRAY = 27,
  VT_CARRAY = 28,
  VT_USERDEFINED = 29,
  VT_LPSTR = 30,
  VT_LPWSTR = 31,
};

static void putU16(std::vector<uint8_t> &Out, uint16_t V) {
  uint8_t B[2];
  write16le(B, V);
  Out.insert(Out.end(), B, B + 2);
}

static void putU32(std::vector<uint8_t> &Out, uint32_t V) {
  uint8_t B[4];
  write32le(B, V);
  Out.insert(Out.end(), B, B + 4);
}

/// Standard OLE Automation LHashValOfNameSysA (case-insensitive ASCII hash).
static uint16_t computeNameHash(StringRef S) {
  uint32_t Hash = 0;
  for (unsigned char C : S) {
    unsigned char Up = static_cast<unsigned char>(std::toupper(C));
    Hash = (Hash << 4) + Up;
    uint32_t Hi = Hash & 0xF0000000u;
    if (Hi != 0)
      Hash ^= (Hi >> 24);
    Hash &= ~Hi;
  }
  return static_cast<uint16_t>(Hash & 0xFFFFu);
}

static uint32_t computeGuidBucket(const std::array<uint8_t, 16> &G) {
  uint32_t Sum = 0;
  for (size_t I = 0; I < 16; I += 2)
    Sum += read16le(G.data() + I);
  return Sum % 32u;
}

class MsftV2Builder {
public:
  MsftV2Builder(const MIDLUnit &Unit, const LibraryDecl &Lib, TargetEnv Env)
      : Unit(Unit), Lib(Lib), Env(Env) {
    PtrSize = getPointerSize(Env);
    IsWin64 = (PtrSize == 8);
    GuidHashBuckets.assign(32, -1);
    NameHashBuckets.assign(128, -1);
  }

  std::vector<uint8_t> build() {
    // 1. Add library GUID (at GuidTab offset 0) and library name (at NameTab 0).
    Guid LibGuid = Lib.Attrs.getUuid().value_or(Guid{});
    uint32_t LibGuidOff = addGuid(LibGuid, -2);
    uint32_t LibNameOff = addName(Lib.Name, -1);

    uint32_t HelpStrOff = 0xFFFFFFFFu;
    if (auto HS = Lib.Attrs.getFirstArg("helpstring"))
      HelpStrOff = addString(*HS);

    // 2. Register imported libraries (e.g. stdole2.tlb) & IUnknown/IDispatch.
    uint32_t StdOleFileOff = 0xFFFFFFFFu;
    uint32_t IUnknownImpOff = 0xFFFFFFFFu;
    uint32_t IDispatchImpOff = 0xFFFFFFFFu;
    if (!Lib.ImportLibs.empty() || !Lib.Interfaces.empty() ||
        !Unit.Interfaces.empty()) {
      Guid StdOleGuid =
          Guid::parse("00020430-0000-0000-c000-000000000046").value();
      StdOleFileOff = addImportFile("stdole2.tlb", StdOleGuid, 2, 0);
      Guid IUnkGuid =
          Guid::parse("00000000-0000-0000-c000-000000000046").value();
      Guid IDispGuid =
          Guid::parse("00020400-0000-0000-c000-000000000046").value();
      IUnknownImpOff =
          addImportInfo(StdOleFileOff, TKIND_INTERFACE, IUnkGuid);
      IDispatchImpOff =
          addImportInfo(StdOleFileOff, TKIND_DISPATCH, IDispGuid);
    }

    // 3. Collect all TypeInfos to include in this library.
    struct PendingTI {
      TKind Kind;
      std::string Name;
      const EnumDecl *Enum = nullptr;
      const StructDecl *Struct = nullptr;
      const TypedefDecl *Typedef = nullptr;
      const InterfaceDecl *Itf = nullptr;
      const CoClassDecl *CoClass = nullptr;
      const ModuleDecl *Mod = nullptr;
    };
    std::vector<PendingTI> Items;

    auto addUnique = [&](PendingTI Item) {
      if (TypeInfoIndex.count(Item.Name))
        return;
      uint32_t Idx = static_cast<uint32_t>(Items.size());
      TypeInfoIndex[Item.Name] = Idx;
      Items.push_back(std::move(Item));
    };

    // Include top-level types referenced by library interfaces/coclasses plus
    // library-local declarations.
    for (const auto &E : Unit.Enums)
      addUnique({TKIND_ENUM, E.effectiveName(), &E, nullptr, nullptr, nullptr,
                 nullptr, nullptr});
    for (const auto &S : Unit.Structs)
      addUnique({S.IsUnion ? TKIND_UNION : TKIND_RECORD, S.effectiveName(),
                 nullptr, &S, nullptr, nullptr, nullptr, nullptr});
    for (const auto &TD : Unit.Typedefs)
      addUnique({TKIND_ALIAS, TD.Name, nullptr, nullptr, &TD, nullptr, nullptr,
                 nullptr});
    for (const auto &I : Unit.Interfaces)
      if (!I.IsForwardDecl && I.isObjectInterface())
        addUnique({I.IsDispInterface ? TKIND_DISPATCH : TKIND_INTERFACE, I.Name,
                   nullptr, nullptr, nullptr, &I, nullptr, nullptr});

    for (const auto &E : Lib.Enums)
      addUnique({TKIND_ENUM, E.effectiveName(), &E, nullptr, nullptr, nullptr,
                 nullptr, nullptr});
    for (const auto &S : Lib.Structs)
      addUnique({S.IsUnion ? TKIND_UNION : TKIND_RECORD, S.effectiveName(),
                 nullptr, &S, nullptr, nullptr, nullptr, nullptr});
    for (const auto &TD : Lib.Typedefs)
      addUnique({TKIND_ALIAS, TD.Name, nullptr, nullptr, &TD, nullptr, nullptr,
                 nullptr});
    for (const auto &I : Lib.Interfaces)
      if (!I.IsForwardDecl)
        addUnique({I.IsDispInterface ? TKIND_DISPATCH : TKIND_INTERFACE, I.Name,
                   nullptr, nullptr, nullptr, &I, nullptr, nullptr});
    for (const auto &CC : Lib.CoClasses)
      addUnique({TKIND_COCLASS, CC.Name, nullptr, nullptr, nullptr, nullptr,
                 &CC, nullptr});
    for (const auto &M : Lib.Modules)
      addUnique({TKIND_MODULE, M.Name, nullptr, nullptr, nullptr, nullptr,
                 nullptr, &M});

    // 4. Build TypeInfo records (0x64 bytes each) and per-TypeInfo member blobs.
    struct BuiltTI {
      std::array<uint32_t, 25> Words{};
      std::vector<uint8_t> MemberBlob;
    };
    std::vector<BuiltTI> BuiltTIs(Items.size());

    for (uint32_t Idx = 0; Idx < Items.size(); ++Idx) {
      const auto &Item = Items[Idx];
      auto &W = BuiltTIs[Idx].Words;
      uint32_t HRefType = Idx * 0x64u;
      uint32_t NameOff = addName(Item.Name, static_cast<int32_t>(HRefType));
      uint32_t GuidOff = 0xFFFFFFFFu;
      uint32_t HelpOff = 0xFFFFFFFFu;
      uint32_t TypeFlags = 0;
      uint16_t CFuncs = 0;
      uint16_t CVars = 0;
      uint32_t SizeInst = PtrSize;
      uint16_t SizeVft = 0;
      uint16_t CImplTypes = 0;
      uint32_t DataType1 = 0xFFFFFFFFu;
      uint32_t DataType2 = 0;

      if (Item.Enum) {
        if (auto G = Item.Enum->Attrs.getUuid())
          GuidOff = addGuid(*G, static_cast<int32_t>(HRefType));
        SizeInst = 4;
        CVars = static_cast<uint16_t>(Item.Enum->Values.size());
        BuiltTIs[Idx].MemberBlob = buildEnumMembers(*Item.Enum);
      } else if (Item.Struct) {
        if (auto G = Item.Struct->Attrs.getUuid())
          GuidOff = addGuid(*G, static_cast<int32_t>(HRefType));
        CVars = static_cast<uint16_t>(Item.Struct->Fields.size());
        SizeInst = static_cast<uint32_t>(
            std::max<size_t>(4, Item.Struct->Fields.size() * 4));
        BuiltTIs[Idx].MemberBlob = buildStructMembers(*Item.Struct);
      } else if (Item.Typedef) {
        SizeInst = 4;
        DataType1 = encodeType(Item.Typedef->Underlying);
      } else if (Item.Itf) {
        const auto &Itf = *Item.Itf;
        if (auto G = Itf.Attrs.getUuid())
          GuidOff = addGuid(*G, static_cast<int32_t>(HRefType));
        if (auto HS = Itf.Attrs.getFirstArg("helpstring"))
          HelpOff = addString(*HS);
        if (Itf.Attrs.has("dual"))
          TypeFlags |= 0x0040; // TYPEFLAG_FDUAL
        if (Itf.Attrs.has("oleautomation"))
          TypeFlags |= 0x1000; // TYPEFLAG_FOLEAUTOMATION
        if (Itf.Attrs.has("hidden"))
          TypeFlags |= 0x0010;
        if (Itf.Attrs.has("nonextensible"))
          TypeFlags |= 0x0080;

        uint32_t BaseSlots = 3;
        if (Itf.BaseName == "IDispatch" || Itf.IsDispInterface) {
          BaseSlots = 7;
          if (IDispatchImpOff != 0xFFFFFFFFu) {
            DataType1 = IDispatchImpOff | 1u; // Imported reference
            CImplTypes = 1;
          }
        } else if (Itf.BaseName == "IUnknown" || Itf.BaseName.empty()) {
          BaseSlots = 3;
          if (IUnknownImpOff != 0xFFFFFFFFu) {
            DataType1 = IUnknownImpOff | 1u;
            CImplTypes = 1;
          }
        } else if (auto It = TypeInfoIndex.find(Itf.BaseName);
                   It != TypeInfoIndex.end()) {
          DataType1 = It->second * 0x64u;
          CImplTypes = 1;
        }

        CFuncs = static_cast<uint16_t>(Itf.Methods.size());
        CVars = static_cast<uint16_t>(Itf.DispProperties.size());
        SizeVft = static_cast<uint16_t>((BaseSlots + CFuncs) * PtrSize);
        BuiltTIs[Idx].MemberBlob =
            buildInterfaceMembers(Itf, BaseSlots * PtrSize);
      } else if (Item.CoClass) {
        const auto &CC = *Item.CoClass;
        if (auto G = CC.Attrs.getUuid())
          GuidOff = addGuid(*G, static_cast<int32_t>(HRefType));
        if (auto HS = CC.Attrs.getFirstArg("helpstring"))
          HelpOff = addString(*HS);
        TypeFlags |= 0x0002; // TYPEFLAG_FCANCREATE
        CImplTypes = static_cast<uint16_t>(CC.Interfaces.size());
        if (!CC.Interfaces.empty()) {
          DataType1 = addCoClassRefs(CC);
        }
      } else if (Item.Mod) {
        CFuncs = static_cast<uint16_t>(Item.Mod->Functions.size());
        CVars = static_cast<uint16_t>(Item.Mod->Constants.size());
      }

      // Fill MSFT_TypeInfoBase (25 x uint32 = 0x64 bytes)
      // Word 0: typekind | (align << 11) | ...
      uint32_t AlignLog = (PtrSize == 8 ? 3u : 2u);
      W[0] = static_cast<uint32_t>(Item.Kind) | (AlignLog << 11) |
             (Item.Kind == TKIND_INTERFACE ? 0x0100u : 0u);
      W[1] = 0; // memoffset (patched after layout)
      W[2] = 0; // res2
      W[3] = 0; // res3
      W[4] = 0; // res4
      W[5] = 0; // res5
      W[6] = static_cast<uint32_t>(CFuncs) |
             (static_cast<uint32_t>(CVars) << 16);
      W[7] = 0; // res7
      W[8] = 0; // res8
      W[9] = 0; // res9
      W[10] = 0; // resA
      W[11] = GuidOff;
      W[12] = TypeFlags;
      W[13] = NameOff;
      W[14] = 0; // version
      W[15] = HelpOff;
      W[16] = 0; // helpstringcontext
      W[17] = 0; // helpcontext
      W[18] = 0xFFFFFFFFu; // oCustData
      W[19] = static_cast<uint32_t>(CImplTypes) |
              (static_cast<uint32_t>(SizeVft) << 16);
      W[20] = SizeInst;
      W[21] = DataType1;
      W[22] = DataType2;
      W[23] = 0;
      W[24] = 0xFFFFFFFFu;
    }

    // 5. Build hash tables (Seg 4: LibTab / GuidHash, Seg 6: NameHash).
    std::vector<uint8_t> LibTabBytes;
    LibTabBytes.reserve(GuidHashBuckets.size() * 4);
    for (int32_t B : GuidHashBuckets)
      putU32(LibTabBytes, static_cast<uint32_t>(B));

    std::vector<uint8_t> NameHashBytes;
    NameHashBytes.reserve(NameHashBuckets.size() * 4);
    for (int32_t B : NameHashBuckets)
      putU32(NameHashBytes, static_cast<uint32_t>(B));

    // 6. Compute exact file layout:
    //    Header (0x54) + TypeInfoOffsets (4*N) + SegDir (15*16 = 0xF0)
    //    + Segments [0..14] + MemberBlobs[0..N-1]
    uint32_t NTI = static_cast<uint32_t>(BuiltTIs.size());
    uint32_t HeaderSize = 0x54u;
    uint32_t TiOffArraySize = NTI * 4u;
    uint32_t SegDirSize = 15u * 16u;
    uint32_t CurOff = HeaderSize + TiOffArraySize + SegDirSize;

    // Placeholder TypeInfoTable size
    uint32_t TiTabSize = NTI * 0x64u;

    struct SegInfo {
      uint32_t Offset = 0xFFFFFFFFu;
      uint32_t Length = 0;
      const std::vector<uint8_t> *Data = nullptr;
    };
    SegInfo Segs[15];
    auto placeSeg = [&](int Idx, const std::vector<uint8_t> *Data,
                        uint32_t FixedLen = 0) {
      uint32_t Len = Data ? static_cast<uint32_t>(Data->size()) : FixedLen;
      if (Len > 0) {
        Segs[Idx].Offset = CurOff;
        Segs[Idx].Length = Len;
        Segs[Idx].Data = Data;
        CurOff += Len;
      }
    };

    placeSeg(0, nullptr, TiTabSize); // Seg 0: TypeInfoTable
    placeSeg(4, &LibTabBytes);       // Seg 4: Guid hash
    placeSeg(5, &GuidTab);           // Seg 5: GuidTable
    placeSeg(3, &RefTab);            // Seg 3: RefTable
    placeSeg(1, &ImpInfoTab);        // Seg 1: ImpInfo
    placeSeg(2, &ImpFilesTab);       // Seg 2: ImpFiles
    placeSeg(6, &NameHashBytes);     // Seg 6: NameHash
    placeSeg(7, &NameTab);           // Seg 7: NameTable
    placeSeg(8, &StringTab);         // Seg 8: StringTable
    placeSeg(9, &TypeDescTab);       // Seg 9: TypeDesc
    placeSeg(10, &ArrayDescTab);     // Seg 10: ArrayDesc

    // Place member blobs and patch each TypeInfo's memoffset (Word 1).
    uint32_t MemberBaseOff = CurOff;
    for (uint32_t I = 0; I < NTI; ++I) {
      if (!BuiltTIs[I].MemberBlob.empty()) {
        BuiltTIs[I].Words[1] = CurOff;
        CurOff += static_cast<uint32_t>(BuiltTIs[I].MemberBlob.size());
      } else {
        BuiltTIs[I].Words[1] = MemberBaseOff;
      }
    }

    // Serialize TypeInfoTable now that memoffsets are known.
    std::vector<uint8_t> TiTabBytes;
    TiTabBytes.reserve(TiTabSize);
    for (const auto &BTI : BuiltTIs)
      for (uint32_t Word : BTI.Words)
        putU32(TiTabBytes, Word);
    Segs[0].Data = &TiTabBytes;

    // 7. Assemble final .tlb byte stream.
    std::vector<uint8_t> Out;
    Out.reserve(CurOff);

    // Header (0x54 bytes)
    auto [LibMaj, LibMin] = Lib.Attrs.getVersion();
    uint32_t SysKind = IsWin64 ? 3u : 1u; // SYS_WIN64=3, SYS_WIN32=1
    (void)Env;
    uint32_t VarFlags = SysKind | 0x40u;

    putU32(Out, 0x5446534Du); // "MSFT"
    putU32(Out, 0x00010002u); // format version 2.1
    putU32(Out, LibGuidOff);
    putU32(Out, 0x00000409u); // LCID en-US
    putU32(Out, 0);           // LCID2
    putU32(Out, VarFlags);
    putU32(Out, static_cast<uint32_t>(LibMaj) |
                    (static_cast<uint32_t>(LibMin) << 16));
    putU32(Out, 0); // LIBFLAGS
    putU32(Out, NTI);
    putU32(Out, HelpStrOff);
    putU32(Out, 0); // helpstringcontext
    putU32(Out, 0); // helpcontext
    putU32(Out, NameCount);
    putU32(Out, NameChars);
    putU32(Out, LibNameOff);
    putU32(Out, 0xFFFFFFFFu); // helpfile
    putU32(Out, 0xFFFFFFFFu); // CustomDataOffset
    putU32(Out, 0x20u);       // GuidHash bucket count
    putU32(Out, 0x80u);       // NameHash bucket count
    putU32(Out, IDispatchImpOff);
    putU32(Out, ImpInfoCount);

    // TypeInfo offset table
    for (uint32_t I = 0; I < NTI; ++I)
      putU32(Out, I * 0x64u);

    // 15 Segment Descriptors
    for (int S = 0; S < 15; ++S) {
      putU32(Out, Segs[S].Offset);
      putU32(Out, Segs[S].Length);
      putU32(Out, 0xFFFFFFFFu);
      putU32(Out, 0x0Fu);
    }

    // Emit placed segments in offset order.
    int PlaceOrder[] = {0, 4, 5, 3, 1, 2, 6, 7, 8, 9, 10};
    for (int S : PlaceOrder) {
      if (Segs[S].Length > 0 && Segs[S].Data)
        Out.insert(Out.end(), Segs[S].Data->begin(), Segs[S].Data->end());
    }

    // Emit TypeInfo member blobs.
    for (const auto &BTI : BuiltTIs)
      Out.insert(Out.end(), BTI.MemberBlob.begin(), BTI.MemberBlob.end());

    return Out;
  }

private:
  const MIDLUnit &Unit;
  const LibraryDecl &Lib;
  TargetEnv Env;
  uint32_t PtrSize = 8;
  bool IsWin64 = true;

  std::vector<int32_t> GuidHashBuckets;
  std::vector<uint8_t> GuidTab;
  std::vector<int32_t> NameHashBuckets;
  std::vector<uint8_t> NameTab;
  uint32_t NameCount = 0;
  uint32_t NameChars = 0;
  StringMap<uint32_t> NameCache;

  std::vector<uint8_t> StringTab;
  std::vector<uint8_t> TypeDescTab;
  std::vector<uint8_t> ArrayDescTab;
  std::vector<uint8_t> ImpInfoTab;
  uint32_t ImpInfoCount = 0;
  std::vector<uint8_t> ImpFilesTab;
  std::vector<uint8_t> RefTab;

  StringMap<uint32_t> TypeInfoIndex;

  uint32_t addGuid(const Guid &G, int32_t HRefType) {
    auto Bytes = G.toWindowsBytes();
    uint32_t Off = static_cast<uint32_t>(GuidTab.size());
    uint32_t Bucket = computeGuidBucket(Bytes);
    int32_t Prev = GuidHashBuckets[Bucket];
    GuidHashBuckets[Bucket] = static_cast<int32_t>(Off);
    GuidTab.insert(GuidTab.end(), Bytes.begin(), Bytes.end());
    putU32(GuidTab, static_cast<uint32_t>(HRefType));
    putU32(GuidTab, static_cast<uint32_t>(Prev));
    return Off;
  }

  uint32_t addName(StringRef Name, int32_t HRefType) {
    auto It = NameCache.find(Name);
    if (It != NameCache.end())
      return It->second;
    uint32_t Off = static_cast<uint32_t>(NameTab.size());
    uint16_t Hash = computeNameHash(Name);
    uint32_t Bucket = Hash % 128u;
    int32_t Prev = NameHashBuckets[Bucket];
    NameHashBuckets[Bucket] = static_cast<int32_t>(Off);

    putU32(NameTab, static_cast<uint32_t>(HRefType));
    putU32(NameTab, static_cast<uint32_t>(Prev));
    uint8_t Len = static_cast<uint8_t>(std::min<size_t>(Name.size(), 255));
    NameTab.push_back(Len);
    NameTab.push_back(0x00);
    putU16(NameTab, Hash);
    NameTab.insert(NameTab.end(), Name.bytes_begin(), Name.bytes_begin() + Len);
    while (NameTab.size() % 4 != 0)
      NameTab.push_back('W');

    ++NameCount;
    NameChars += Len;
    NameCache[Name] = Off;
    return Off;
  }

  uint32_t addString(StringRef S) {
    uint32_t Off = static_cast<uint32_t>(StringTab.size());
    uint16_t Len = static_cast<uint16_t>(std::min<size_t>(S.size(), 65535));
    putU16(StringTab, Len);
    StringTab.insert(StringTab.end(), S.bytes_begin(), S.bytes_begin() + Len);
    while (StringTab.size() % 4 != 0)
      StringTab.push_back('W');
    return Off;
  }

  uint32_t addImportFile(StringRef Filename, const Guid &G, uint16_t Maj,
                         uint16_t Min) {
    uint32_t Off = static_cast<uint32_t>(ImpFilesTab.size());
    uint32_t GuidOff = addGuid(G, -1);
    putU32(ImpFilesTab, GuidOff);
    putU32(ImpFilesTab, 0); // lcid
    putU16(ImpFilesTab, Maj);
    putU16(ImpFilesTab, Min);
    uint16_t EncLen = static_cast<uint16_t>(Filename.size() << 2);
    putU16(ImpFilesTab, EncLen);
    ImpFilesTab.insert(ImpFilesTab.end(), Filename.bytes_begin(),
                       Filename.bytes_end());
    while (ImpFilesTab.size() % 4 != 0)
      ImpFilesTab.push_back('W');
    return Off;
  }

  uint32_t addImportInfo(uint32_t ImpFileOff, TKind Kind, const Guid &G) {
    uint32_t Off = static_cast<uint32_t>(ImpInfoTab.size());
    uint32_t GuidOff = addGuid(G, -1);
    putU16(ImpInfoTab, 1); // count / flags
    ImpInfoTab.push_back(0x01); // flags: guid-based import
    ImpInfoTab.push_back(static_cast<uint8_t>(Kind));
    putU32(ImpInfoTab, ImpFileOff);
    putU32(ImpInfoTab, GuidOff);
    ++ImpInfoCount;
    return Off;
  }

  uint32_t addTypeDesc(uint16_t VT, uint32_t Payload) {
    uint32_t Off = static_cast<uint32_t>(TypeDescTab.size());
    putU16(TypeDescTab, VT);
    putU16(TypeDescTab, 0x7FFE);
    putU32(TypeDescTab, Payload);
    return Off;
  }

  uint32_t encodeBaseType(const TypeRef &T) {
    StringRef B = T.BaseName;
    auto builtin = [](uint16_t VT) -> uint32_t {
      return 0x80000000u | (static_cast<uint32_t>(VT) << 16) |
             static_cast<uint32_t>(VT);
    };
    if (B == "void")
      return builtin(VT_VOID);
    if (B == "HRESULT" || B == "SCODE")
      return builtin(VT_HRESULT);
    if (B == "BSTR")
      return builtin(VT_BSTR);
    if (B == "VARIANT")
      return builtin(VT_VARIANT);
    if (B == "VARIANT_BOOL")
      return builtin(VT_BOOL);
    if (B == "LPWSTR" || B == "LPCWSTR" || B == "OLECHAR")
      return builtin(VT_LPWSTR);
    if (B == "LPSTR" || B == "LPCSTR")
      return builtin(VT_LPSTR);
    if (B == "long" || B == "LONG" || B == "INT32" || B == "int")
      return builtin(T.IsUnsigned ? VT_UI4 : VT_I4);
    if (B == "ULONG" || B == "DWORD" || B == "UINT" || B == "UINT32")
      return builtin(VT_UI4);
    if (B == "short" || B == "SHORT" || B == "INT16")
      return builtin(T.IsUnsigned ? VT_UI2 : VT_I2);
    if (B == "USHORT" || B == "WORD" || B == "UINT16")
      return builtin(VT_UI2);
    if (B == "char" || B == "CHAR" || B == "small")
      return builtin(T.IsUnsigned ? VT_UI1 : VT_I1);
    if (B == "byte" || B == "BYTE" || B == "boolean")
      return builtin(VT_UI1);
    if (B == "float" || B == "FLOAT")
      return builtin(VT_R4);
    if (B == "double" || B == "DOUBLE")
      return builtin(VT_R8);
    if (B == "hyper" || B == "__int64" || B == "INT64")
      return builtin(T.IsUnsigned ? VT_UI8 : VT_I8);
    if (B == "UINT64")
      return builtin(VT_UI8);
    if (B == "IUnknown")
      return builtin(VT_UNKNOWN);
    if (B == "IDispatch")
      return builtin(VT_DISPATCH);

    if (auto It = TypeInfoIndex.find(B); It != TypeInfoIndex.end())
      return addTypeDesc(VT_USERDEFINED, It->second * 0x64u);

    return builtin(VT_I4);
  }

  uint32_t encodeType(const TypeRef &T) {
    uint32_t Inner = encodeBaseType(T);
    for (int I = 0; I < T.PointerDepth; ++I)
      Inner = addTypeDesc(VT_PTR, Inner);
    return Inner;
  }

  uint32_t addCoClassRefs(const CoClassDecl &CC) {
    uint32_t FirstOff = static_cast<uint32_t>(RefTab.size());
    for (size_t I = 0; I < CC.Interfaces.size(); ++I) {
      const auto &Ref = CC.Interfaces[I];
      uint32_t HRef = 0xFFFFFFFFu;
      if (auto It = TypeInfoIndex.find(Ref.InterfaceName);
          It != TypeInfoIndex.end())
        HRef = It->second * 0x64u;
      uint32_t ImplFlags = 0;
      if (Ref.Attrs.has("default"))
        ImplFlags |= 0x1; // IMPLTYPEFLAG_FDEFAULT
      if (Ref.Attrs.has("source"))
        ImplFlags |= 0x2; // IMPLTYPEFLAG_FSOURCE
      if (Ref.Attrs.has("restricted"))
        ImplFlags |= 0x4; // IMPLTYPEFLAG_FRESTRICTED

      uint32_t NextOff = (I + 1 < CC.Interfaces.size())
                             ? static_cast<uint32_t>(RefTab.size() + 16)
                             : 0xFFFFFFFFu;
      putU32(RefTab, HRef);
      putU32(RefTab, ImplFlags);
      putU32(RefTab, 0xFFFFFFFFu); // oCustData
      putU32(RefTab, NextOff);
    }
    return FirstOff;
  }

  std::vector<uint8_t> buildEnumMembers(const EnumDecl &ED) {
    std::vector<uint8_t> Records;
    std::vector<uint32_t> MemberIds;
    std::vector<uint32_t> NameOffs;
    std::vector<uint32_t> RecOffs;

    for (size_t I = 0; I < ED.Values.size(); ++I) {
      const auto &V = ED.Values[I];
      RecOffs.push_back(static_cast<uint32_t>(Records.size()));
      MemberIds.push_back(0x40000000u + static_cast<uint32_t>(I));
      NameOffs.push_back(addName(V.Name, -1));

      // MSFT_VarRecord (20 bytes)
      putU16(Records, 20);
      putU16(Records, static_cast<uint16_t>(I));
      putU32(Records, 0x80000000u | (static_cast<uint32_t>(VT_I4) << 16) |
                          static_cast<uint32_t>(VT_I4));
      putU32(Records, 0); // varFlags
      putU32(Records, 0x80000000u | (static_cast<uint32_t>(V.Value) & 0x3FFFFFFFu));
      putU16(Records, 2); // VAR_CONST
      putU16(Records, 0);
    }

    return finalizeMemberBlob(Records, MemberIds, NameOffs, RecOffs);
  }

  std::vector<uint8_t> buildStructMembers(const StructDecl &SD) {
    std::vector<uint8_t> Records;
    std::vector<uint32_t> MemberIds;
    std::vector<uint32_t> NameOffs;
    std::vector<uint32_t> RecOffs;

    uint32_t FieldOff = 0;
    for (size_t I = 0; I < SD.Fields.size(); ++I) {
      const auto &F = SD.Fields[I];
      RecOffs.push_back(static_cast<uint32_t>(Records.size()));
      MemberIds.push_back(0x40000000u + static_cast<uint32_t>(I));
      NameOffs.push_back(addName(F.Name, -1));

      putU16(Records, 20);
      putU16(Records, 0x0014);
      putU32(Records, encodeType(F.Type));
      putU32(Records, 0);
      putU32(Records, FieldOff);
      putU16(Records, 0); // VAR_PERINSTANCE
      putU16(Records, 0);
      FieldOff += (F.Type.PointerDepth > 0 ? PtrSize : 4u);
    }

    return finalizeMemberBlob(Records, MemberIds, NameOffs, RecOffs);
  }

  std::vector<uint8_t> buildInterfaceMembers(const InterfaceDecl &Itf,
                                             uint32_t StartOVft) {
    std::vector<uint8_t> Records;
    std::vector<uint32_t> MemberIds;
    std::vector<uint32_t> NameOffs;
    std::vector<uint32_t> RecOffs;

    uint32_t CurOVft = StartOVft;
    for (size_t I = 0; I < Itf.Methods.size(); ++I) {
      const auto &M = Itf.Methods[I];
      RecOffs.push_back(static_cast<uint32_t>(Records.size()));

      uint32_t DispId = 0x60020000u + static_cast<uint32_t>(I);
      if (auto IdStr = M.Attrs.getFirstArg("id")) {
        uint64_t Parsed = 0;
        if (!StringRef(*IdStr).getAsInteger(0, Parsed))
          DispId = static_cast<uint32_t>(Parsed);
      }
      MemberIds.push_back(DispId);
      NameOffs.push_back(addName(M.Name, -1));

      uint16_t NumParams = static_cast<uint16_t>(M.Params.size());
      uint16_t RecSize = static_cast<uint16_t>(24 + NumParams * 12);

      // InvokeKind: FUNC=1, PROPERTYGET=2, PROPERTYPUT=4, PROPERTYPUTREF=8
      uint32_t InvKind = 1;
      if (M.Attrs.has("propget"))
        InvKind = 2;
      else if (M.Attrs.has("propput"))
        InvKind = 4;
      else if (M.Attrs.has("propputref"))
        InvKind = 8;

      // FKCCIC: funcKind(bits 0..2)=FUNC_PUREVIRTUAL(1), invokeKind(3..6),
      // callconv(8..11)=CC_STDCALL(4), bit 14 = has param names, bits 16..31 =
      // 0-based function index.
      uint32_t FKCCIC = 1u | (InvKind << 3) | (4u << 8) |
                        (NumParams > 0 ? 0x4000u : 0u) |
                        (static_cast<uint32_t>(I) << 16);

      putU16(Records, RecSize);
      putU16(Records, static_cast<uint16_t>(I));
      putU32(Records, encodeType(M.ReturnType));
      putU32(Records, 0);
      putU16(Records, static_cast<uint16_t>(CurOVft));
      putU16(Records, static_cast<uint16_t>(0x3Cu + NumParams * 0x10u));
      putU32(Records, FKCCIC);
      putU16(Records, NumParams);
      putU16(Records, 0); // cParamsOpt

      for (const auto &P : M.Params) {
        uint32_t PFlags = 0;
        if (P.Attrs.has("in"))
          PFlags |= 0x01; // PARAMFLAG_FIN
        if (P.Attrs.has("out"))
          PFlags |= 0x02; // PARAMFLAG_FOUT
        if (P.Attrs.has("retval"))
          PFlags |= 0x08; // PARAMFLAG_FRETVAL
        if (P.Attrs.has("optional"))
          PFlags |= 0x10; // PARAMFLAG_FOPT
        putU32(Records, encodeType(P.Type));
        putU32(Records, addName(P.Name, -1));
        putU32(Records, PFlags);
      }

      CurOVft += PtrSize;
    }

    return finalizeMemberBlob(Records, MemberIds, NameOffs, RecOffs);
  }

  static std::vector<uint8_t>
  finalizeMemberBlob(const std::vector<uint8_t> &Records,
                     const std::vector<uint32_t> &MemberIds,
                     const std::vector<uint32_t> &NameOffs,
                     const std::vector<uint32_t> &RecOffs) {
    std::vector<uint8_t> Blob;
    putU32(Blob, static_cast<uint32_t>(Records.size()));
    Blob.insert(Blob.end(), Records.begin(), Records.end());
    for (uint32_t Id : MemberIds)
      putU32(Blob, Id);
    for (uint32_t N : NameOffs)
      putU32(Blob, N);
    for (uint32_t R : RecOffs)
      putU32(Blob, R);
    return Blob;
  }
};

} // namespace

Expected<std::vector<uint8_t>> llvm::midl::emitTypeLib(const MIDLUnit &Unit,
                                                       const MidlOptions &Opts) {
  if (Unit.Libraries.empty())
    return createStringError(inconvertibleErrorCode(),
                             "no library block found for .tlb generation");
  MsftV2Builder Builder(Unit, Unit.Libraries[0], Opts.Env);
  return Builder.build();
}
