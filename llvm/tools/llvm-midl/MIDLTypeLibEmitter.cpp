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
#include <set>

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

// OLE Automation VARKIND values.
enum VarKind : uint16_t {
  VAR_PERINSTANCE = 0,
  VAR_STATIC = 1,
  VAR_CONST = 2,
  VAR_DISPATCH = 3,
};

// OLE Automation FUNCKIND values.
enum FuncKind : uint32_t {
  FUNC_VIRTUAL = 0,
  FUNC_PUREVIRTUAL = 1,
  FUNC_NONVIRTUAL = 2,
  FUNC_STATIC = 3,
  FUNC_DISPATCH = 4,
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

static uint32_t countVtblSlots(const InterfaceDecl &Itf) {
  uint32_t C = 0;
  for (const auto &M : Itf.Methods)
    if (!M.Attrs.has("call_as"))
      ++C;
  return C;
}

class MsftV2Builder {
public:
  MsftV2Builder(const MIDLUnit &Unit, const LibraryDecl &Lib,
                const MidlOptions &Opts)
      : Unit(Unit), Lib(Lib), Env(Opts.Env), PackAlign(Opts.PackAlign) {
    PtrSize = getPointerSize(Env);
    IsWin64 = (PtrSize == 8);
    if (PackAlign == 0)
      PackAlign = 8;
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

    // 2. Register imported libraries (stdole2.tlb) & IUnknown/IDispatch.
    uint32_t StdOleFileOff = 0xFFFFFFFFu;
    uint32_t IUnknownImpOff = 0xFFFFFFFFu;
    uint32_t IDispatchImpOff = 0xFFFFFFFFu;
    if (!Lib.ImportLibs.empty() || !Lib.Interfaces.empty() ||
        !Unit.Interfaces.empty()) {
      Guid StdOleGuid =
          Guid::parse("00020430-0000-0000-c000-000000000046").value();
      StdOleFileOff = addImportFile("stdole2.tlb", StdOleGuid, 2, 0);
      Guid IDispGuid =
          Guid::parse("00020400-0000-0000-c000-000000000046").value();
      Guid IUnkGuid =
          Guid::parse("00000000-0000-0000-c000-000000000046").value();
      // MSFT v2 imports IDispatch with TKIND_INTERFACE so both dual interfaces
      // and pure dispinterfaces can resolve GetRefTypeInfo cleanly.
      IDispatchImpOff =
          addImportInfo(StdOleFileOff, TKIND_INTERFACE, IDispGuid);
      IUnknownImpOff =
          addImportInfo(StdOleFileOff, TKIND_INTERFACE, IUnkGuid);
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
      bool IsEncapsulatedOuter = false;
      std::string InnerUnionName;
    };
    std::vector<PendingTI> Items;

    auto addUnique = [&](PendingTI Item) {
      if (Item.Name.empty() || TypeInfoIndex.count(Item.Name))
        return;
      uint32_t Idx = static_cast<uint32_t>(Items.size());
      TypeInfoIndex[Item.Name] = Idx;
      Items.push_back(std::move(Item));
    };

    auto addStruct = [&](const StructDecl &S) {
      if (S.IsEncapsulatedUnion) {
        std::string OuterName = S.effectiveName();
        std::string InnerName = "__MIDL_" + OuterName + "_union";
        addUnique({TKIND_RECORD, OuterName, nullptr, &S, nullptr, nullptr,
                   nullptr, nullptr, /*IsEncapsulatedOuter=*/true, InnerName});
        addUnique({TKIND_UNION, InnerName, nullptr, &S, nullptr, nullptr,
                   nullptr, nullptr, /*IsEncapsulatedOuter=*/false, ""});
      } else {
        addUnique({S.IsUnion ? TKIND_UNION : TKIND_RECORD, S.effectiveName(),
                   nullptr, &S, nullptr, nullptr, nullptr, nullptr});
      }
    };

    auto kindForInterface = [](const InterfaceDecl &I) -> TKind {
      // In MSFT v2, both pure dispinterfaces and [dual] interfaces are stored
      // with TKIND_DISPATCH (with bit 4 set in typekind word for [dual]).
      if (I.IsDispInterface || I.Attrs.has("dual"))
        return TKIND_DISPATCH;
      return TKIND_INTERFACE;
    };

    // Include non-imported top-level types referenced by library plus
    // library-local declarations.
    for (const auto &E : Unit.Enums)
      if (!E.IsImported)
        addUnique({TKIND_ENUM, E.effectiveName(), &E, nullptr, nullptr, nullptr,
                   nullptr, nullptr});
    for (const auto &S : Unit.Structs)
      if (!S.IsImported)
        addStruct(S);
    for (const auto &TD : Unit.Typedefs)
      if (!TD.IsImported)
        addUnique({TKIND_ALIAS, TD.Name, nullptr, nullptr, &TD, nullptr, nullptr,
                   nullptr});
    for (const auto &I : Unit.Interfaces)
      if (!I.IsImported && !I.IsForwardDecl && I.isObjectInterface())
        addUnique({kindForInterface(I), I.Name, nullptr, nullptr, nullptr, &I,
                   nullptr, nullptr});

    for (const auto &E : Lib.Enums)
      addUnique({TKIND_ENUM, E.effectiveName(), &E, nullptr, nullptr, nullptr,
                 nullptr, nullptr});
    for (const auto &S : Lib.Structs)
      addStruct(S);
    for (const auto &TD : Lib.Typedefs)
      addUnique({TKIND_ALIAS, TD.Name, nullptr, nullptr, &TD, nullptr, nullptr,
                 nullptr});
    for (const auto &I : Lib.Interfaces)
      if (!I.IsForwardDecl)
        addUnique({kindForInterface(I), I.Name, nullptr, nullptr, nullptr, &I,
                   nullptr, nullptr});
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
      uint32_t TypeAlign = PtrSize;
      bool IsDual = false;

      if (Item.Enum) {
        if (auto G = Item.Enum->Attrs.getUuid())
          GuidOff = addGuid(*G, static_cast<int32_t>(HRefType));
        SizeInst = 4;
        TypeAlign = 4;
        CVars = static_cast<uint16_t>(Item.Enum->Values.size());
        if (CVars > 0)
          BuiltTIs[Idx].MemberBlob = buildEnumMembers(*Item.Enum);
      } else if (Item.Struct) {
        if (auto G = Item.Struct->Attrs.getUuid())
          GuidOff = addGuid(*G, static_cast<int32_t>(HRefType));
        uint32_t ComputedSize = 4;
        uint32_t ComputedAlign = 4;
        if (Item.IsEncapsulatedOuter) {
          CVars = 2;
          BuiltTIs[Idx].MemberBlob = buildEncapsulatedUnionMembers(
              *Item.Struct, Item.InnerUnionName, ComputedSize, ComputedAlign);
        } else {
          CVars = static_cast<uint16_t>(Item.Struct->Fields.size());
          if (CVars > 0)
            BuiltTIs[Idx].MemberBlob =
                buildStructMembers(*Item.Struct, ComputedSize, ComputedAlign);
        }
        SizeInst = ComputedSize;
        TypeAlign = ComputedAlign;
      } else if (Item.Typedef) {
        auto [Sz, Al] = computeTypeSizeAndAlign(Item.Typedef->Underlying);
        SizeInst = Sz;
        TypeAlign = Al;
        DataType1 = encodeType(Item.Typedef->Underlying);
      } else if (Item.Itf) {
        const auto &Itf = *Item.Itf;
        IsDual = Itf.Attrs.has("dual") && !Itf.IsDispInterface;
        if (auto G = Itf.Attrs.getUuid())
          GuidOff = addGuid(*G, static_cast<int32_t>(HRefType));
        if (auto HS = Itf.Attrs.getFirstArg("helpstring"))
          HelpOff = addString(*HS);
        if (IsDual) {
          TypeFlags |= 0x0040u; // TYPEFLAG_FDUAL
          TypeFlags |= 0x1000u; // TYPEFLAG_FDISPATCHABLE
        }
        if (Itf.IsDispInterface)
          TypeFlags |= 0x1000u; // TYPEFLAG_FDISPATCHABLE
        if (Itf.Attrs.has("oleautomation"))
          TypeFlags |= 0x0100u; // TYPEFLAG_FOLEAUTOMATION
        if (Itf.Attrs.has("hidden"))
          TypeFlags |= 0x0010u; // TYPEFLAG_FHIDDEN
        if (Itf.Attrs.has("nonextensible"))
          TypeFlags |= 0x0080u; // TYPEFLAG_FNONEXTENSIBLE

        if (Itf.IsDispInterface) {
          // Pure dispinterface: inherits IDispatch via Header.IDispatchImpOff.
          TypeAlign = 4;
          CImplTypes = 1;
          SizeVft = static_cast<uint16_t>(PtrSize);
          DataType1 = 0xFFFFFFFFu;
          DataType2 = 0;

          // If this dispinterface wraps an interface (`dispinterface D {
          // interface IBase; };`), pull methods from the wrapped interface.
          const InterfaceDecl *Wrapped = nullptr;
          if (Itf.Methods.empty() && Itf.DispProperties.empty() &&
              !Itf.BaseName.empty())
            Wrapped = Unit.findInterface(Itf.BaseName);

          const auto &Methods = Wrapped ? Wrapped->Methods : Itf.Methods;
          const auto &Props = Itf.DispProperties;
          CFuncs = static_cast<uint16_t>(Methods.size());
          CVars = static_cast<uint16_t>(Props.size());
          if (CFuncs > 0 || CVars > 0)
            BuiltTIs[Idx].MemberBlob = buildDispInterfaceMembers(Methods, Props);
        } else {
          // Classic COM interface or [dual] interface.
          auto [BaseSlots, InheritDepth] =
              computeBaseInfo(Itf.BaseName.empty() ? "IUnknown" : Itf.BaseName);
          if (Itf.BaseName == "IDispatch") {
            if (IDispatchImpOff != 0xFFFFFFFFu) {
              DataType1 = IDispatchImpOff | 1u;
              CImplTypes = 1;
            }
          } else if (Itf.BaseName == "IUnknown" || Itf.BaseName.empty()) {
            if (IUnknownImpOff != 0xFFFFFFFFu) {
              DataType1 = IUnknownImpOff | 1u;
              CImplTypes = 1;
            }
          } else if (auto It = TypeInfoIndex.find(Itf.BaseName);
                     It != TypeInfoIndex.end()) {
            DataType1 = It->second * 0x64u;
            CImplTypes = 1;
          } else if (IUnknownImpOff != 0xFFFFFFFFu) {
            DataType1 = IUnknownImpOff | 1u;
            CImplTypes = 1;
          }

          DataType2 = (BaseSlots << 16) | (InheritDepth & 0xFFFFu);
          // Only non-[call_as] methods appear in the vtable / typelib.
          std::vector<const MethodDecl *> VisibleMethods;
          for (const auto &M : Itf.Methods)
            if (!M.Attrs.has("call_as"))
              VisibleMethods.push_back(&M);

          CFuncs = static_cast<uint16_t>(VisibleMethods.size());
          CVars = 0;
          SizeVft = static_cast<uint16_t>((BaseSlots + CFuncs) * PtrSize);
          if (CFuncs > 0)
            BuiltTIs[Idx].MemberBlob = buildInterfaceMembers(
                VisibleMethods, BaseSlots * PtrSize, InheritDepth);
        }
      } else if (Item.CoClass) {
        const auto &CC = *Item.CoClass;
        if (auto G = CC.Attrs.getUuid())
          GuidOff = addGuid(*G, static_cast<int32_t>(HRefType));
        if (auto HS = CC.Attrs.getFirstArg("helpstring"))
          HelpOff = addString(*HS);
        if (!CC.Attrs.has("noncreatable"))
          TypeFlags |= 0x0002u; // TYPEFLAG_FCANCREATE
        CImplTypes = static_cast<uint16_t>(CC.Interfaces.size());
        if (!CC.Interfaces.empty())
          DataType1 = addCoClassRefs(CC);
      } else if (Item.Mod) {
        const auto &Mod = *Item.Mod;
        TypeAlign = 1;
        SizeInst = 2;
        if (auto DllName = Mod.Attrs.getFirstArg("dllname"))
          DataType1 = addString(*DllName);
        if (auto HS = Mod.Attrs.getFirstArg("helpstring"))
          HelpOff = addString(*HS);
        CFuncs = static_cast<uint16_t>(Mod.Functions.size());
        CVars = static_cast<uint16_t>(Mod.Constants.size());
        if (CFuncs > 0 || CVars > 0)
          BuiltTIs[Idx].MemberBlob = buildModuleMembers(Mod);
      }

      // Fill MSFT_TypeInfoBase (25 x uint32 = 0x64 bytes)
      // Word 0: (Idx << 16) | (align << 11) | (align << 6) | 0x20 |
      //         (IsDual ? 0x10 : 0) | typekind
      uint32_t ClampedAlign = std::min<uint32_t>(TypeAlign, 16u);
      W[0] = (Idx << 16) | (ClampedAlign << 11) | (ClampedAlign << 6) |
             0x0020u | (IsDual ? 0x0010u : 0u) |
             static_cast<uint32_t>(Item.Kind);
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
    placeSeg(11, &CustDataTab);      // Seg 11: CustData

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
    uint32_t VarFlags = SysKind | 0x40u;
    uint32_t HeaderIDisp =
        (IDispatchImpOff != 0xFFFFFFFFu) ? (IDispatchImpOff | 1u) : 0xFFFFFFFFu;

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
    putU32(Out, HeaderIDisp); // IDispatch HRefType (ImpInfoOff | 1)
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
    int PlaceOrder[] = {0, 4, 5, 3, 1, 2, 6, 7, 8, 9, 10, 11};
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
  uint32_t PackAlign = 8;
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
  std::vector<uint8_t> CustDataTab;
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

  uint32_t addCustDataI4(int32_t Val) {
    uint32_t Off = static_cast<uint32_t>(CustDataTab.size());
    putU16(CustDataTab, VT_I4);
    putU32(CustDataTab, static_cast<uint32_t>(Val));
    while (CustDataTab.size() % 4 != 0)
      CustDataTab.push_back('W');
    return Off;
  }

  uint32_t addCustDataBstr(StringRef S) {
    uint32_t Off = static_cast<uint32_t>(CustDataTab.size());
    putU16(CustDataTab, VT_BSTR);
    putU32(CustDataTab, static_cast<uint32_t>(S.size()));
    CustDataTab.insert(CustDataTab.end(), S.bytes_begin(), S.bytes_end());
    while (CustDataTab.size() % 4 != 0)
      CustDataTab.push_back('W');
    return Off;
  }

  uint32_t encodeConstI4(int64_t Val) {
    // MSFT v2 inline constant encoding: bit 31 = 1, bits 26..30 = VT,
    // bits 0..25 = 26-bit unsigned integer value. Negative or large values
    // must be stored out-of-line in Segment 11 (CustData).
    if (Val >= 0 && Val <= 0x03FFFFFFLL)
      return 0x80000000u | (static_cast<uint32_t>(VT_I4) << 26) |
             static_cast<uint32_t>(Val);
    return addCustDataI4(static_cast<int32_t>(Val));
  }

  uint32_t encodeDefaultValue(StringRef Raw) {
    StringRef S = Raw.trim();
    if (S.size() >= 2 && S.front() == '"' && S.back() == '"')
      return addCustDataBstr(S.slice(1, S.size() - 1));
    if (S.equals_insensitive("true"))
      return 0x80000000u | (static_cast<uint32_t>(VT_BOOL) << 26) | 0xFFFFu;
    if (S.equals_insensitive("false"))
      return 0x80000000u | (static_cast<uint32_t>(VT_BOOL) << 26);
    int64_t Val = 0;
    if (!S.getAsInteger(0, Val))
      return encodeConstI4(Val);
    return addCustDataBstr(S);
  }

  uint32_t addImportFile(StringRef Filename, const Guid &G, uint16_t Maj,
                         uint16_t Min) {
    uint32_t Off = static_cast<uint32_t>(ImpFilesTab.size());
    uint32_t GuidOff = addGuid(G, static_cast<int32_t>(Off | 2u));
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
    uint32_t GuidOff = addGuid(G, static_cast<int32_t>(Off | 1u));
    putU16(ImpInfoTab, static_cast<uint16_t>(ImpInfoCount)); // slot index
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

  std::pair<uint32_t, uint32_t> computeBaseInfo(StringRef BaseName) const {
    std::set<std::string> Visited;
    uint32_t Slots = 0;
    uint32_t Depth = 0;
    std::string Cur = BaseName.str();
    while (!Cur.empty() && Visited.insert(Cur).second) {
      if (Cur == "IUnknown") {
        Slots += 3;
        Depth += 1;
        return {Slots, Depth};
      }
      if (Cur == "IDispatch") {
        Slots += 7;
        Depth += 2;
        return {Slots, Depth};
      }
      if (const InterfaceDecl *Parent = Unit.findInterface(Cur)) {
        Slots += countVtblSlots(*Parent);
        Depth += 1;
        Cur = Parent->BaseName.empty() ? "IUnknown" : Parent->BaseName;
      } else {
        Slots += 3;
        Depth += 1;
        return {Slots, Depth};
      }
    }
    return {3, 1};
  }

  std::pair<uint32_t, uint32_t>
  computeTypeSizeAndAlign(const TypeRef &T,
                          std::set<std::string> *Visited = nullptr) const {
    if (T.PointerDepth > 0 || T.IsSafeArray)
      return {PtrSize, PtrSize};
    StringRef B = T.BaseName;
    if (B == "char" || B == "CHAR" || B == "small" || B == "byte" ||
        B == "BYTE" || B == "boolean")
      return {1, 1};
    if (B == "short" || B == "SHORT" || B == "USHORT" || B == "WORD" ||
        B == "INT16" || B == "UINT16" || B == "VARIANT_BOOL" ||
        B == "wchar_t" || B == "WCHAR" || B == "OLECHAR")
      return {2, 2};
    if (B == "long" || B == "LONG" || B == "ULONG" || B == "DWORD" ||
        B == "int" || B == "UINT" || B == "INT32" || B == "UINT32" ||
        B == "float" || B == "FLOAT" || B == "HRESULT" || B == "SCODE")
      return {4, 4};
    if (B == "double" || B == "DOUBLE" || B == "hyper" || B == "__int64" ||
        B == "long long" || B == "INT64" || B == "UINT64" || B == "CY" ||
        B == "DATE")
      return {8, 8};
    if (B == "BSTR" || B == "LPSTR" || B == "LPCSTR" || B == "LPWSTR" ||
        B == "LPCWSTR" || B == "IUnknown" || B == "IDispatch" || B == "HWND" ||
        B == "HANDLE" || B == "HINSTANCE" || B == "PVOID" || B == "LPVOID")
      return {PtrSize, PtrSize};
    if (B == "VARIANT")
      return {IsWin64 ? 24u : 16u, PtrSize};
    if (B == "GUID" || B == "IID" || B == "CLSID")
      return {16, 4};

    // Check user-defined enums, typedefs, structs in Unit & Lib.
    std::set<std::string> LocalVisited;
    if (!Visited)
      Visited = &LocalVisited;
    if (!Visited->insert(B.str()).second)
      return {4, 4};

    for (const auto &E : Unit.Enums)
      if (E.effectiveName() == B || E.Name == B)
        return {4, 4};
    for (const auto &E : Lib.Enums)
      if (E.effectiveName() == B || E.Name == B)
        return {4, 4};
    for (const auto &TD : Unit.Typedefs)
      if (TD.Name == B)
        return computeTypeSizeAndAlign(TD.Underlying, Visited);
    for (const auto &TD : Lib.Typedefs)
      if (TD.Name == B)
        return computeTypeSizeAndAlign(TD.Underlying, Visited);

    auto measureStruct = [&](const StructDecl &SD) -> std::pair<uint32_t, uint32_t> {
      uint32_t Off = 0;
      uint32_t MaxAlign = 1;
      uint32_t MaxSize = 0;
      for (const auto &F : SD.Fields) {
        auto [FSz, FAl] = computeTypeSizeAndAlign(F.Type, Visited);
        FAl = std::min(FAl, PackAlign);
        if (FAl == 0)
          FAl = 1;
        MaxAlign = std::max(MaxAlign, FAl);
        if (SD.IsUnion) {
          MaxSize = std::max(MaxSize, FSz);
        } else {
          Off = static_cast<uint32_t>(alignTo(Off, FAl));
          Off += FSz;
        }
      }
      uint32_t Total = SD.IsUnion ? MaxSize : Off;
      Total = static_cast<uint32_t>(alignTo(std::max<uint32_t>(Total, 1u), MaxAlign));
      return {Total, MaxAlign};
    };

    for (const auto &S : Unit.Structs)
      if (S.effectiveName() == B || S.Name == B)
        return measureStruct(S);
    for (const auto &S : Lib.Structs)
      if (S.effectiveName() == B || S.Name == B)
        return measureStruct(S);

    return {4, 4};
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
    if (B == "hyper" || B == "__int64" || B == "long long" || B == "INT64")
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

  static uint32_t extraTypeDescBytes(const TypeRef &T) {
    // Each VT_PTR or VT_SAFEARRAY level requires a nested 8-byte 32-bit
    // TYPEDESC allocation in oleaut32's GetFuncDesc / GetVarDesc buffer.
    if (T.IsSafeArray && !T.GenericArgs.empty())
      return 8u * (1u + static_cast<uint32_t>(T.PointerDepth)) +
             extraTypeDescBytes(T.GenericArgs[0]);
    int EffectivePtrs = T.PointerDepth;
    if ((T.BaseName == "IUnknown" || T.BaseName == "IDispatch") &&
        EffectivePtrs > 0)
      --EffectivePtrs;
    return 8u * static_cast<uint32_t>(std::max(EffectivePtrs, 0));
  }

  uint32_t encodeType(const TypeRef &T) {
    if (T.IsSafeArray && !T.GenericArgs.empty()) {
      uint32_t Elem = encodeType(T.GenericArgs[0]);
      uint32_t SA = addTypeDesc(VT_SAFEARRAY, Elem);
      for (int I = 0; I < T.PointerDepth; ++I)
        SA = addTypeDesc(VT_PTR, SA);
      return SA;
    }

    uint32_t Inner = encodeBaseType(T);
    int EffectivePtrs = T.PointerDepth;
    // VT_UNKNOWN and VT_DISPATCH already represent single-indirection
    // interface pointers (IUnknown* / IDispatch*) in OLE Automation.
    if ((T.BaseName == "IUnknown" || T.BaseName == "IDispatch") &&
        EffectivePtrs > 0)
      --EffectivePtrs;

    for (int I = 0; I < EffectivePtrs; ++I)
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

  static void appendVarRecord(std::vector<uint8_t> &Records, uint16_t VarIdx,
                              uint32_t DataType, uint32_t VarFlags,
                              uint16_t VKind, uint16_t CbSizeVarDesc,
                              uint32_t OffsValue) {
    // MSFT_VarRecord (20 bytes):
    // +0:  uint16 recSize (20), uint16 varIndex
    // +4:  uint32 dataType
    // +8:  uint32 varFlags
    // +12: uint16 varKind, uint16 cbSizeVARDESC
    // +16: uint32 offsValue (oInst or inline/CustData constant)
    putU16(Records, 20);
    putU16(Records, VarIdx);
    putU32(Records, DataType);
    putU32(Records, VarFlags);
    putU16(Records, VKind);
    putU16(Records, CbSizeVarDesc);
    putU32(Records, OffsValue);
  }

  std::vector<uint8_t> buildEnumMembers(const EnumDecl &ED) {
    std::vector<uint8_t> Records;
    std::vector<uint32_t> MemberIds;
    std::vector<uint32_t> NameOffs;
    std::vector<uint32_t> RecOffs;

    // Enum constants use VT_INT (0x16) / VT_I4 (0x03): 0x80030016.
    const uint32_t EnumDT = 0x80000000u | (static_cast<uint32_t>(VT_I4) << 16) |
                            static_cast<uint32_t>(VT_INT);

    for (size_t I = 0; I < ED.Values.size(); ++I) {
      const auto &V = ED.Values[I];
      RecOffs.push_back(static_cast<uint32_t>(Records.size()));
      MemberIds.push_back(0x40000000u + static_cast<uint32_t>(I));
      NameOffs.push_back(addName(V.Name, -1));

      appendVarRecord(Records, static_cast<uint16_t>(I), EnumDT, /*Flags=*/0,
                      VAR_CONST, /*cbSizeVARDESC=*/0x0034,
                      encodeConstI4(V.Value));
    }

    return finalizeMemberBlob(Records, MemberIds, NameOffs, RecOffs);
  }

  std::vector<uint8_t> buildStructMembers(const StructDecl &SD,
                                          uint32_t &OutSizeInst,
                                          uint32_t &OutAlign) {
    std::vector<uint8_t> Records;
    std::vector<uint32_t> MemberIds;
    std::vector<uint32_t> NameOffs;
    std::vector<uint32_t> RecOffs;

    uint32_t CurOff = 0;
    uint32_t MaxAlign = 1;
    uint32_t MaxSize = 0;

    for (size_t I = 0; I < SD.Fields.size(); ++I) {
      const auto &F = SD.Fields[I];
      auto [FSz, FAl] = computeTypeSizeAndAlign(F.Type);
      FAl = std::min(FAl, PackAlign);
      if (FAl == 0)
        FAl = 1;
      MaxAlign = std::max(MaxAlign, FAl);

      uint32_t FieldOff = 0;
      if (SD.IsUnion) {
        FieldOff = 0;
        MaxSize = std::max(MaxSize, FSz);
      } else {
        CurOff = static_cast<uint32_t>(alignTo(CurOff, FAl));
        FieldOff = CurOff;
        CurOff += FSz;
      }

      RecOffs.push_back(static_cast<uint32_t>(Records.size()));
      MemberIds.push_back(0x40000000u + static_cast<uint32_t>(I));
      NameOffs.push_back(addName(F.Name.empty() ? ("field" + std::to_string(I))
                                                : F.Name,
                                 -1));

      appendVarRecord(Records, static_cast<uint16_t>(I), encodeType(F.Type),
                      /*Flags=*/0, VAR_PERINSTANCE,
                      static_cast<uint16_t>(0x0024u +
                                            extraTypeDescBytes(F.Type)),
                      FieldOff);
    }

    uint32_t Total = SD.IsUnion ? MaxSize : CurOff;
    OutSizeInst =
        static_cast<uint32_t>(alignTo(std::max<uint32_t>(Total, 1u), MaxAlign));
    OutAlign = MaxAlign;

    return finalizeMemberBlob(Records, MemberIds, NameOffs, RecOffs);
  }

  std::vector<uint8_t>
  buildEncapsulatedUnionMembers(const StructDecl &SD, StringRef InnerUnionName,
                                uint32_t &OutSizeInst, uint32_t &OutAlign) {
    std::vector<uint8_t> Records;
    std::vector<uint32_t> MemberIds;
    std::vector<uint32_t> NameOffs;
    std::vector<uint32_t> RecOffs;

    auto [SwSz, SwAl] = computeTypeSizeAndAlign(SD.SwitchType);
    SwAl = std::max<uint32_t>(1u, std::min(SwAl, PackAlign));

    uint32_t UnionSize = 1;
    uint32_t UnionAlign = 1;
    for (const auto &F : SD.Fields) {
      auto [FSz, FAl] = computeTypeSizeAndAlign(F.Type);
      FAl = std::max<uint32_t>(1u, std::min(FAl, PackAlign));
      UnionAlign = std::max(UnionAlign, FAl);
      UnionSize = std::max(UnionSize, FSz);
    }
    UnionSize = static_cast<uint32_t>(alignTo(UnionSize, UnionAlign));

    uint32_t UnionOff = static_cast<uint32_t>(alignTo(SwSz, UnionAlign));
    uint32_t MaxAlign = std::max(SwAl, UnionAlign);
    OutSizeInst =
        static_cast<uint32_t>(alignTo(UnionOff + UnionSize, MaxAlign));
    OutAlign = MaxAlign;

    // Field 0: switch discriminator.
    RecOffs.push_back(static_cast<uint32_t>(Records.size()));
    MemberIds.push_back(0x40000000u);
    NameOffs.push_back(
        addName(SD.SwitchName.empty() ? "tag" : SD.SwitchName, -1));
    appendVarRecord(Records, 0, encodeType(SD.SwitchType), /*Flags=*/0,
                    VAR_PERINSTANCE,
                    static_cast<uint16_t>(0x0024u +
                                          extraTypeDescBytes(SD.SwitchType)),
                    0);

    // Field 1: nested union UDT.
    uint32_t InnerDT =
        addTypeDesc(VT_USERDEFINED, TypeInfoIndex[InnerUnionName.str()] * 0x64u);
    RecOffs.push_back(static_cast<uint32_t>(Records.size()));
    MemberIds.push_back(0x40000001u);
    NameOffs.push_back(addName(
        SD.UnionMemberName.empty() ? "tagged_union" : SD.UnionMemberName, -1));
    appendVarRecord(Records, 1, InnerDT, /*Flags=*/0, VAR_PERINSTANCE,
                    /*cbSizeVARDESC=*/0x0024u, UnionOff);

    return finalizeMemberBlob(Records, MemberIds, NameOffs, RecOffs);
  }

  void appendFuncRecord(std::vector<uint8_t> &Records,
                        std::vector<uint32_t> &MemberIds,
                        std::vector<uint32_t> &NameOffs,
                        std::vector<uint32_t> &RecOffs, uint16_t FuncIdx,
                        const MethodDecl &M, uint32_t FKind, uint16_t OVft,
                        uint32_t DefaultDispId,
                        std::optional<uint32_t> EntryOff = std::nullopt,
                        bool EntryIsOrdinal = false) {
    RecOffs.push_back(static_cast<uint32_t>(Records.size()));

    uint32_t DispId = DefaultDispId;
    if (auto IdStr = M.Attrs.getFirstArg("id")) {
      uint64_t Parsed = 0;
      if (!StringRef(*IdStr).getAsInteger(0, Parsed))
        DispId = static_cast<uint32_t>(Parsed);
    }
    MemberIds.push_back(DispId);
    NameOffs.push_back(addName(M.Name, -1));

    // InvokeKind: FUNC=1, PROPERTYGET=2, PROPERTYPUT=4, PROPERTYPUTREF=8
    uint32_t InvKind = 1;
    if (M.Attrs.has("propget"))
      InvKind = 2;
    else if (M.Attrs.has("propput"))
      InvKind = 4;
    else if (M.Attrs.has("propputref"))
      InvKind = 8;

    bool HasRetval = false;
    bool HasDefaultValues = false;
    uint16_t NumOpt = 0;
    for (const auto &P : M.Params) {
      if (P.Attrs.has("retval"))
        HasRetval = true;
      if (P.Attrs.has("defaultvalue"))
        HasDefaultValues = true;
      if (P.Attrs.has("optional"))
        ++NumOpt;
    }

    uint16_t NumParams = static_cast<uint16_t>(M.Params.size());
    bool HasEntry = EntryOff.has_value();
    uint16_t HeaderBytes = HasEntry ? 36 : 24;
    uint16_t DefaultBytes = HasDefaultValues ? NumParams * 4 : 0;
    uint16_t RecSize =
        static_cast<uint16_t>(HeaderBytes + DefaultBytes + NumParams * 12);

    // FKCCIC:
    //   bits 0..2:   funcKind (PUREVIRTUAL=1, STATIC=3, DISPATCH=4)
    //   bits 3..6:   invokeKind (FUNC=1, GET=2, PUT=4, PUTREF=8)
    //   bits 8..11:  callconv (CC_STDCALL=4)
    //   bit 12:      has default parameter values (0x1000)
    //   bit 13:      oEntry is ordinal (0x2000)
    //   bit 14:      has [retval] parameter (0x4000)
    //   bits 16..31: function index
    uint32_t FKCCIC = (FKind & 0x7u) | (InvKind << 3) | (4u << 8) |
                      (HasDefaultValues ? 0x1000u : 0u) |
                      (EntryIsOrdinal ? 0x2000u : 0u) |
                      (HasRetval ? 0x4000u : 0u) |
                      (static_cast<uint32_t>(FuncIdx) << 16);

    uint32_t CbFuncDesc = 0x34u + static_cast<uint32_t>(NumParams) * 0x10u +
                          extraTypeDescBytes(M.ReturnType);
    for (const auto &P : M.Params) {
      CbFuncDesc += extraTypeDescBytes(P.Type);
      if (P.Attrs.has("defaultvalue"))
        CbFuncDesc += 0x18u; // sizeof(PARAMDESCEX_32)
    }

    putU16(Records, RecSize);
    putU16(Records, FuncIdx);
    putU32(Records, encodeType(M.ReturnType));
    putU32(Records, 0); // funcFlags
    putU16(Records, OVft);
    putU16(Records, static_cast<uint16_t>(CbFuncDesc));
    putU32(Records, FKCCIC);
    putU16(Records, NumParams);
    putU16(Records, NumOpt);

    if (HasEntry) {
      putU32(Records, 0);           // HelpContext
      putU32(Records, 0xFFFFFFFFu); // oHelpString
      putU32(Records, *EntryOff);   // oEntry (StringTab offset or ordinal)
    }

    if (HasDefaultValues) {
      for (const auto &P : M.Params) {
        if (auto DefVal = P.Attrs.getFirstArg("defaultvalue"))
          putU32(Records, encodeDefaultValue(*DefVal));
        else
          putU32(Records, 0xFFFFFFFFu);
      }
    }

    for (size_t PI = 0; PI < M.Params.size(); ++PI) {
      const auto &P = M.Params[PI];
      uint32_t PFlags = 0;
      if (P.Attrs.has("in"))
        PFlags |= 0x01; // PARAMFLAG_FIN
      if (P.Attrs.has("out"))
        PFlags |= 0x02; // PARAMFLAG_FOUT
      if (P.Attrs.has("retval"))
        PFlags |= 0x08; // PARAMFLAG_FRETVAL
      if (P.Attrs.has("optional"))
        PFlags |= 0x10; // PARAMFLAG_FOPT
      if (P.Attrs.has("defaultvalue"))
        PFlags |= 0x30; // PARAMFLAG_FOPT | PARAMFLAG_FHASDEFAULT
      if (PFlags == 0)
        PFlags = 0x01; // Default [in]

      // For propput/propputref, MSFT v2 leaves the last value parameter name
      // offset as 0xFFFFFFFF.
      uint32_t PNameOff =
          ((InvKind == 4 || InvKind == 8) && PI + 1 == M.Params.size())
              ? 0xFFFFFFFFu
              : addName(P.Name, -1);

      putU32(Records, encodeType(P.Type));
      putU32(Records, PNameOff);
      putU32(Records, PFlags);
    }
  }

  std::vector<uint8_t>
  buildInterfaceMembers(ArrayRef<const MethodDecl *> Methods,
                        uint32_t StartOVft, uint32_t InheritDepth) {
    std::vector<uint8_t> Records;
    std::vector<uint32_t> MemberIds;
    std::vector<uint32_t> NameOffs;
    std::vector<uint32_t> RecOffs;

    uint32_t BaseDispId = 0x60000000u | ((InheritDepth & 0xFFFFu) << 16);
    uint32_t CurOVft = StartOVft;
    for (size_t I = 0; I < Methods.size(); ++I) {
      appendFuncRecord(Records, MemberIds, NameOffs, RecOffs,
                       static_cast<uint16_t>(I), *Methods[I], FUNC_PUREVIRTUAL,
                       static_cast<uint16_t>(CurOVft),
                       BaseDispId + static_cast<uint32_t>(I));
      CurOVft += PtrSize;
    }

    return finalizeMemberBlob(Records, MemberIds, NameOffs, RecOffs);
  }

  std::vector<uint8_t>
  buildDispInterfaceMembers(const std::vector<MethodDecl> &Methods,
                            const std::vector<FieldDecl> &Props) {
    std::vector<uint8_t> Records;
    std::vector<uint32_t> MemberIds;
    std::vector<uint32_t> NameOffs;
    std::vector<uint32_t> RecOffs;

    for (size_t I = 0; I < Methods.size(); ++I) {
      appendFuncRecord(Records, MemberIds, NameOffs, RecOffs,
                       static_cast<uint16_t>(I), Methods[I], FUNC_DISPATCH,
                       /*OVft=*/0, 0x60020000u + static_cast<uint32_t>(I));
    }

    for (size_t I = 0; I < Props.size(); ++I) {
      const auto &P = Props[I];
      RecOffs.push_back(static_cast<uint32_t>(Records.size()));
      uint32_t DispId = 0x40000000u + static_cast<uint32_t>(I);
      if (auto IdStr = P.Attrs.getFirstArg("id")) {
        uint64_t Parsed = 0;
        if (!StringRef(*IdStr).getAsInteger(0, Parsed))
          DispId = static_cast<uint32_t>(Parsed);
      }
      MemberIds.push_back(DispId);
      NameOffs.push_back(addName(P.Name, -1));

      uint32_t VarFlags = P.Attrs.has("readonly") ? 0x0001u : 0u;
      appendVarRecord(Records, static_cast<uint16_t>(I), encodeType(P.Type),
                      VarFlags, VAR_DISPATCH, /*cbSizeVARDESC=*/0x0024,
                      /*OffsValue=*/0);
    }

    return finalizeMemberBlob(Records, MemberIds, NameOffs, RecOffs);
  }

  std::vector<uint8_t> buildModuleMembers(const ModuleDecl &Mod) {
    std::vector<uint8_t> Records;
    std::vector<uint32_t> MemberIds;
    std::vector<uint32_t> NameOffs;
    std::vector<uint32_t> RecOffs;

    for (size_t I = 0; I < Mod.Functions.size(); ++I) {
      const auto &Fn = Mod.Functions[I];
      uint32_t EntryVal = 0xFFFFFFFFu;
      bool IsOrd = false;
      if (auto E = Fn.Attrs.getFirstArg("entry")) {
        StringRef ES = StringRef(*E).trim();
        uint64_t Ord = 0;
        if (!ES.empty() && !ES.getAsInteger(0, Ord)) {
          EntryVal = static_cast<uint32_t>(Ord) | 0x80000000u;
          IsOrd = true;
        } else {
          if (ES.size() >= 2 && ES.front() == '"' && ES.back() == '"')
            ES = ES.drop_front().drop_back();
          EntryVal = addString(ES);
        }
      } else {
        EntryVal = addString(Fn.Name);
      }

      appendFuncRecord(Records, MemberIds, NameOffs, RecOffs,
                       static_cast<uint16_t>(I), Fn, FUNC_STATIC, /*OVft=*/0,
                       0x60000000u + static_cast<uint32_t>(I), EntryVal, IsOrd);
    }

    for (size_t I = 0; I < Mod.Constants.size(); ++I) {
      const auto &C = Mod.Constants[I];
      RecOffs.push_back(static_cast<uint32_t>(Records.size()));
      MemberIds.push_back(0x40000000u +
                          static_cast<uint32_t>(Mod.Functions.size() + I));
      NameOffs.push_back(addName(C.Name, -1));

      StringRef ValStr = StringRef(C.ValueExpr).trim();
      uint32_t DT = encodeType(C.Type);
      uint32_t OffsVal = 0;

      // Determine whether this is a string constant or integer constant.
      bool IsStr = false;
      StringRef Unquoted = ValStr;
      if (Unquoted.consume_front("L\"") && Unquoted.consume_back("\""))
        IsStr = true;
      else if (Unquoted.consume_front("\"") && Unquoted.consume_back("\""))
        IsStr = true;
      else if (C.Type.BaseName == "LPSTR" || C.Type.BaseName == "LPCSTR" ||
               C.Type.BaseName == "LPWSTR" || C.Type.BaseName == "LPCWSTR" ||
               C.Type.BaseName == "BSTR")
        IsStr = true;

      if (IsStr) {
        DT = 0xFFFE0000u | static_cast<uint32_t>(VT_LPSTR);
        OffsVal = addCustDataBstr(Unquoted);
      } else {
        int64_t IntVal = 0;
        StringRef Clean = ValStr;
        while (!Clean.empty() &&
               (Clean.back() == 'u' || Clean.back() == 'U' ||
                Clean.back() == 'l' || Clean.back() == 'L'))
          Clean = Clean.drop_back();
        Clean.getAsInteger(0, IntVal);
        OffsVal = encodeConstI4(IntVal);
      }

      appendVarRecord(Records, static_cast<uint16_t>(I), DT, /*Flags=*/0,
                      VAR_CONST, /*cbSizeVARDESC=*/0x0034, OffsVal);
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
  MsftV2Builder Builder(Unit, Unit.Libraries[0], Opts);
  return Builder.build();
}
