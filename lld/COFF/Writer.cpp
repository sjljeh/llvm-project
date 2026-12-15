//===- Writer.cpp ---------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "Writer.h"
#include "COFFLinkerContext.h"
#include "CallGraphSort.h"
#include "Config.h"
#include "DLL.h"
#include "InputFiles.h"
#include "LLDMapFile.h"
#include "MapFile.h"
#include "PDB.h"
#include "SymbolTable.h"
#include "Symbols.h"
#include "Target.h"
#include "lld/Common/ErrorHandler.h"
#include "lld/Common/Memory.h"
#include "lld/Common/Timer.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/DebugInfo/PDB/Native/RawTypes.h"
#include "llvm/IR/Mangler.h"
#include "llvm/MC/StringTableBuilder.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileOutputBuffer.h"
#include "llvm/Support/FormatAdapters.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/NTRISCWinEH.h"
#include "llvm/Support/Parallel.h"
#include "llvm/Support/RISCVWinEH.h"
#include "llvm/Support/RandomNumberGenerator.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/TimeProfiler.h"
#include "llvm/Support/xxhash.h"
#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <tuple>
#include <utility>

using namespace llvm;
using namespace llvm::COFF;
using namespace llvm::object;
using namespace llvm::support;
using namespace llvm::support::endian;
using namespace lld;
using namespace lld::coff;

/* To re-generate DOSProgram:
$ cat > /tmp/DOSProgram.asm
org 0
        ; Copy cs to ds.
        push cs
        pop ds
        ; Point ds:dx at the $-terminated string.
        mov dx, str
        ; Int 21/AH=09h: Write string to standard output.
        mov ah, 0x9
        int 0x21
        ; Int 21/AH=4Ch: Exit with return code (in AL).
        mov ax, 0x4C01
        int 0x21
str:
        db 'This program cannot be run in DOS mode.$'
align 8, db 0
$ nasm -fbin /tmp/DOSProgram.asm -o /tmp/DOSProgram.bin
$ xxd -i /tmp/DOSProgram.bin
*/
static unsigned char dosProgram[] = {
  0x0e, 0x1f, 0xba, 0x0e, 0x00, 0xb4, 0x09, 0xcd, 0x21, 0xb8, 0x01, 0x4c,
  0xcd, 0x21, 0x54, 0x68, 0x69, 0x73, 0x20, 0x70, 0x72, 0x6f, 0x67, 0x72,
  0x61, 0x6d, 0x20, 0x63, 0x61, 0x6e, 0x6e, 0x6f, 0x74, 0x20, 0x62, 0x65,
  0x20, 0x72, 0x75, 0x6e, 0x20, 0x69, 0x6e, 0x20, 0x44, 0x4f, 0x53, 0x20,
  0x6d, 0x6f, 0x64, 0x65, 0x2e, 0x24, 0x00, 0x00
};
// The DOS program link.exe writes.
static unsigned char dosProgramLinkExe[] = {
  0x0e, 0x1f, 0xba, 0x0e, 0x00, 0xb4, 0x09, 0xcd, 0x21, 0xb8, 0x01, 0x4c,
  0xcd, 0x21, 0x54, 0x68, 0x69, 0x73, 0x20, 0x70, 0x72, 0x6f, 0x67, 0x72,
  0x61, 0x6d, 0x20, 0x63, 0x61, 0x6e, 0x6e, 0x6f, 0x74, 0x20, 0x62, 0x65,
  0x20, 0x72, 0x75, 0x6e, 0x20, 0x69, 0x6e, 0x20, 0x44, 0x4f, 0x53, 0x20,
  0x6d, 0x6f, 0x64, 0x65, 0x2e, 0x0d, 0x0d, 0x0a, 0x24, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00
};
static_assert(sizeof(dosProgramLinkExe) == 64, "");

static_assert(sizeof(dosProgram) % 8 == 0,
              "DOSProgram size must be multiple of 8");
static_assert((sizeof(dos_header) + sizeof(dosProgram)) % 8 == 0,
              "DOSStub size must be multiple of 8");

static const int numberOfDataDirectory = 16;

namespace {

class DebugDirectoryChunk : public NonSectionChunk {
public:
  DebugDirectoryChunk(const COFFLinkerContext &c,
                      const std::vector<std::pair<COFF::DebugType, Chunk *>> &r)
      : records(r), ctx(c) {}

  size_t getSize() const override {
    return records.size() * sizeof(debug_directory);
  }

  void writeTo(uint8_t *b) const override {
    auto *d = reinterpret_cast<debug_directory *>(b);

    for (const std::pair<COFF::DebugType, Chunk *> &record : records) {
      Chunk *c = record.second;
      const OutputSection *os = ctx.getOutputSection(c);
      uint64_t offs = os->getFileOff() + (c->getRVA() - os->getRVA());
      fillEntry(d, record.first, c->getSize(), c->getRVA(), offs);
      ++d;
    }
  }

  void getFixups(const COFFLinkerContext &linkerCtx,
                 std::vector<pdb::FixupRecord> &out) const override {
    uint32_t entryRVA = getRVA();
    for (auto [type, payload] : records) {
      if (type == COFF::IMAGE_DEBUG_TYPE_CODEVIEW) {
        // FIXUP records describe image addresses, so record AddressOfRawData
        // rather than PointerToRawData, which is a file offset.
        uint32_t siteRVA =
            entryRVA + offsetof(debug_directory, AddressOfRawData);
        out.emplace_back(getAddr32NBRelocType(linkerCtx.config.machine), 0,
                         siteRVA, payload->getRVA());
      }
      entryRVA += sizeof(debug_directory);
    }
  }

  void setTimeDateStamp(uint32_t timeDateStamp) {
    for (support::ulittle32_t *tds : timeDateStamps)
      *tds = timeDateStamp;
  }

private:
  void fillEntry(debug_directory *d, COFF::DebugType debugType, size_t size,
                 uint64_t rva, uint64_t offs) const {
    d->Characteristics = 0;
    d->TimeDateStamp = 0;
    d->MajorVersion = 0;
    d->MinorVersion = 0;
    d->Type = debugType;
    d->SizeOfData = size;
    d->AddressOfRawData = rva;
    d->PointerToRawData = offs;

    timeDateStamps.push_back(&d->TimeDateStamp);
  }

  mutable std::vector<support::ulittle32_t *> timeDateStamps;
  const std::vector<std::pair<COFF::DebugType, Chunk *>> &records;
  const COFFLinkerContext &ctx;
};

class ReproDebugRecordChunk : public NonSectionChunk {
public:
  ReproDebugRecordChunk() { setAlignment(4); }

  size_t getSize() const override { return 36; }

  void writeTo(uint8_t *b) const override {
    // Zero-initialized prior to hashing; backfilled in Writer::writeBuildId.
    data = b;
    memset(b, 0, 36);
    write32le(b, 32);
  }

  mutable uint8_t *data = nullptr;
};

class CVDebugRecordChunk : public NonSectionChunk {
public:
  CVDebugRecordChunk(const COFFLinkerContext &c) : ctx(c) {}

  size_t getSize() const override {
    return sizeof(codeview::DebugInfo) + ctx.config.pdbAltPath.size() + 1;
  }

  void writeTo(uint8_t *b) const override {
    // Save off the DebugInfo entry to backfill the file signature (build id)
    // in Writer::writeBuildId
    buildId = reinterpret_cast<codeview::DebugInfo *>(b);

    // variable sized field (PDB Path)
    char *p = reinterpret_cast<char *>(b + sizeof(*buildId));
    if (!ctx.config.pdbAltPath.empty())
      memcpy(p, ctx.config.pdbAltPath.data(), ctx.config.pdbAltPath.size());
    p[ctx.config.pdbAltPath.size()] = '\0';
  }

  mutable codeview::DebugInfo *buildId = nullptr;

private:
  const COFFLinkerContext &ctx;
};

class ExtendedDllCharacteristicsChunk : public NonSectionChunk {
public:
  ExtendedDllCharacteristicsChunk(uint32_t c) : characteristics(c) {}

  size_t getSize() const override { return 4; }

  void writeTo(uint8_t *buf) const override { write32le(buf, characteristics); }

  uint32_t characteristics = 0;
};

// PartialSection represents a group of chunks that contribute to an
// OutputSection. Collating a collection of PartialSections of same name and
// characteristics constitutes the OutputSection.
class PartialSectionKey {
public:
  StringRef name;
  unsigned characteristics;

  bool operator<(const PartialSectionKey &other) const {
    int c = name.compare(other.name);
    if (c > 0)
      return false;
    if (c == 0)
      return characteristics < other.characteristics;
    return true;
  }
};

struct ChunkRange {
  Chunk *first = nullptr, *last = nullptr;
};

// The writer writes a SymbolTable result to a file.
// Volatile metadata directory (IMAGE_VOLATILE_METADATA) plus its sorted
// volatile access RVA table and info range table, as link.exe emits in
// .rdata$voltmd for x86 and x64.
class VolatileMetadataChunk : public NonSectionChunk {
public:
  struct InfoRange {
    Chunk *first;
    Chunk *last;
  };

  VolatileMetadataChunk() { setAlignment(4); }

  size_t getSize() const override {
    return 24 + accesses.size() * sizeof(uint32_t) +
           ranges.size() * 2 * sizeof(uint32_t);
  }

  void writeTo(uint8_t *buf) const override {
    memset(buf, 0, getSize());
    write32le(buf + 0, 24);
    write16le(buf + 4, minVersion);
    write16le(buf + 6, maxVersion);

    uint32_t accessOff = 24;
    uint32_t accessSize = static_cast<uint32_t>(accesses.size() * 4);
    if (accessSize) {
      write32le(buf + 8, rva + accessOff);
      write32le(buf + 12, accessSize);
      std::vector<uint32_t> rvas;
      rvas.reserve(accesses.size());
      for (const ChunkAndOffset &co : accesses)
        rvas.push_back(co.inputChunk->getRVA() + co.offset);
      llvm::sort(rvas);
      for (size_t i = 0; i != rvas.size(); ++i)
        write32le(buf + accessOff + i * 4, rvas[i]);
    }

    uint32_t rangeOff = accessOff + accessSize;
    uint32_t rangeSize = static_cast<uint32_t>(ranges.size() * 8);
    if (rangeSize) {
      write32le(buf + 16, rva + rangeOff);
      write32le(buf + 20, rangeSize);
      std::vector<std::pair<uint32_t, uint32_t>> rangePairs;
      rangePairs.reserve(ranges.size());
      for (const InfoRange &r : ranges) {
        uint32_t start = r.first->getRVA();
        uint32_t end = r.last->getRVA() + r.last->getSize();
        rangePairs.emplace_back(start, end - start);
      }
      llvm::sort(rangePairs);
      for (size_t i = 0; i != rangePairs.size(); ++i) {
        write32le(buf + rangeOff + i * 8, rangePairs[i].first);
        write32le(buf + rangeOff + i * 8 + 4, rangePairs[i].second);
      }
    }
  }

  uint16_t minVersion = 0x8000;
  uint16_t maxVersion = 0x8000;
  std::vector<ChunkAndOffset> accesses;
  std::vector<InfoRange> ranges;
};

// NTUW images on Alpha, MIPS and PowerPC
// hold 8-byte .pdata entries. A 20-byte NT 4.0 entry from a legacy object is
// embedded verbatim in an UNW_Legacy .xdata record, which an 8-byte entry
// points to.
class NTUWLegacyRecordsChunk : public NonSectionChunk {
public:
  NTUWLegacyRecordsChunk(COFFLinkerContext &ctx, SectionChunk *legacy)
      : ctx(ctx), legacy(legacy) {
    setAlignment(4);
    for (const coff_relocation &rel : legacy->getRelocs()) {
      if (ctx.target->isMetadataRelocation(rel) || !isAbsolute32(rel.Type))
        continue;
      relocMap.try_emplace(rel.VirtualAddress,
                           legacy->file->getSymbol(rel.SymbolTableIndex));
    }
  }
  static constexpr uint32_t recordSize =
      NTRISCWinEH::UnwindHeaderSize + NTRISCWinEH::LegacyEntrySize;
  size_t numEntries() const {
    return legacy->getSize() / NTRISCWinEH::LegacyEntrySize;
  }
  size_t getSize() const override { return numEntries() * recordSize; }
  MachineTypes getMachine() const override { return legacy->getMachine(); }

  // The relocated value of the word at offset off of the legacy section, and
  // whether it needs a base relocation.
  std::pair<uint32_t, bool> field(uint32_t off) const {
    ArrayRef<uint8_t> contents = legacy->getContents();
    uint32_t value = read32le(contents.data() + off);
    auto it = relocMap.find(off);
    if (it != relocMap.end()) {
      auto *d = dyn_cast_or_null<Defined>(it->second);
      if (!d)
        return {value, false};
      if (auto *a = dyn_cast<DefinedAbsolute>(d))
        return {uint32_t(a->getVA() + value), false};
      return {uint32_t(ctx.config.imageBase + d->getRVA() + value), true};
    }
    return {value, false};
  }

  uint32_t beginRVA(size_t i) const {
    return field(i * NTRISCWinEH::LegacyEntrySize).first - ctx.config.imageBase;
  }

  void writeTo(uint8_t *buf) const override {
    for (size_t i = 0, e = numEntries(); i != e; ++i) {
      uint8_t *p = buf + i * recordSize;
      uint32_t base = i * NTRISCWinEH::LegacyEntrySize;
      uint32_t words[5];
      for (unsigned f = 0; f != 5; ++f)
        words[f] = field(base + 4 * f).first;
      memset(p, 0, recordSize);
      write32le(p + 0, NTRISCWinEH::UnwindMagic);
      write16le(p + 4, NTRISCWinEH::UnwindHeaderSize);
      write32le(p + 8, recordSize);
      write32le(p + 12, NTRISCWinEH::UNW_Legacy);
      write32le(p + 16, words[4] >= words[0] ? words[4] - words[0] : 0);
      write16le(p + 30, NTRISCWinEH::STATE_Integer);
      write32le(p + 32, words[1] >= words[0] ? words[1] - words[0] : 0);
      for (unsigned f = 0; f != 5; ++f)
        write32le(p + NTRISCWinEH::UnwindHeaderSize + 4 * f, words[f]);
    }
  }

  void getBaserels(std::vector<Baserel> *res) override {
    for (size_t i = 0, e = numEntries(); i != e; ++i)
      for (unsigned f = 0; f != 5; ++f)
        if (field(i * NTRISCWinEH::LegacyEntrySize + 4 * f).second)
          res->emplace_back(rva + i * recordSize +
                                NTRISCWinEH::UnwindHeaderSize + 4 * f,
                            getMachine());
  }

private:
  bool isAbsolute32(uint16_t type) const {
    switch (legacy->getMachine()) {
    case IMAGE_FILE_MACHINE_ALPHA:
      return type == IMAGE_REL_ALPHA_REFLONG;
    case IMAGE_FILE_MACHINE_R4000:
      return type == IMAGE_REL_MIPS_REFWORD;
    case IMAGE_FILE_MACHINE_POWERPC:
      return type == IMAGE_REL_PPC_ADDR32;
    default:
      return false;
    }
  }

  COFFLinkerContext &ctx;
  SectionChunk *legacy;
  DenseMap<uint32_t, Symbol *> relocMap;
};

class NTUWLegacyPdataChunk : public NonSectionChunk {
public:
  explicit NTUWLegacyPdataChunk(NTUWLegacyRecordsChunk *records)
      : records(records) {
    setAlignment(4);
  }
  size_t getSize() const override {
    return records->numEntries() * NTRISCWinEH::RuntimeFunctionSize;
  }
  MachineTypes getMachine() const override { return records->getMachine(); }
  void writeTo(uint8_t *buf) const override {
    for (size_t i = 0, e = records->numEntries(); i != e; ++i) {
      write32le(buf + 8 * i, records->beginRVA(i));
      write32le(buf + 8 * i + 4,
                records->getRVA() + i * NTUWLegacyRecordsChunk::recordSize);
    }
  }

private:
  NTUWLegacyRecordsChunk *records;
};

class Writer {
public:
  Writer(COFFLinkerContext &c)
      : buffer(c.e.outputBuffer), strtab(StringTableBuilder::WinCOFF),
        delayIdata(c), ctx(c) {}
  void run();

private:
  void calculateStubDependentSizes();
  void createSections();
  void createMiscChunks();
  void createImportTables();
  void appendImportThunks();
  void locateImportTables();
  void createExportTable();
  StringRef getMergeDestination(StringRef fromSection, StringRef toSection);
  void mergeSection(const std::map<StringRef, StringRef>::value_type &p);
  void mergeSections();
  void sortSectionsLikeLinkExe();

  void sortSectionsByRank();
  void sortECChunks();
  void appendECImportTables();
  void removeUnusedSections();
  void layoutSections();
  void assignAddresses();
  bool isInRange(uint16_t relType, uint64_t s, uint64_t p, int margin,
                 MachineTypes machine);
  std::pair<Defined *, bool>
  getThunk(DenseMap<std::pair<uint64_t, int64_t>, Defined *> &lastThunks,
           Defined *target, int64_t addend, uint64_t p, uint16_t type,
           int margin, MachineTypes machine);
  bool createThunks(OutputSection *os, int margin, bool exact);
  // Whether thunks are added like link.exe does: only for branches that are
  // out of range, keeping the thunks of earlier passes (ARMNT).
  bool useExactThunks() const { return ctx.config.machine == ARMNT; }
  struct RangeThunk {
    Defined *sym;
    Defined *target;
    int64_t addend;
  };
  // Thunks created so far, kept across passes with useExactThunks().
  DenseMap<Chunk *, RangeThunk> rangeThunks;
  DenseMap<std::pair<ObjFile *, Defined *>, uint32_t> rangeThunkSymtabIndices;
  bool verifyRanges(const std::vector<Chunk *> chunks);
  void createECCodeMap();
  void finalizeAddresses();
  void removeEmptySections();
  void assignOutputSectionIndices();
  void createSymbolAndStringTable();
  void openFile(StringRef outputPath);
  template <typename PEHeaderTy> void writeHeader();
  void createSEHTable();
  void createRuntimePseudoRelocs();
  void createECChunks();
  void insertCtorDtorSymbols();
  void insertBssDataStartEndSymbols();
  void markSymbolsWithRelocations(ObjFile *file, SymbolRVASet &usedSymbols);
  void createGuardCFTables();
  void markSymbolsForRVATable(ObjFile *file,
                              ArrayRef<SectionChunk *> symIdxChunks,
                              SymbolRVASet &tableSymbols);
  void getSymbolsFromSections(ObjFile *file,
                              ArrayRef<SectionChunk *> symIdxChunks,
                              std::vector<Symbol *> &symbols);
  void maybeAddRVATable(SymbolRVASet tableSymbols, StringRef tableSym,
                        StringRef countSym, bool hasFlag = false,
                        bool setThumbBit = false);
  void setSectionPermissions();
  void populateVolatileMetadata();
  void setECSymbols();
  void writeSections();
  void writeBuildId();
  void writePEChecksum();
  void sortSections();
  template <typename T>
  void sortExceptionTable(const ChunkRange &exceptionTable);
  void sortRISCV64ExceptionTable(ChunkRange &exceptionTable);
  void sortExceptionTables();
  void sortCRTSectionChunks(std::vector<Chunk *> &chunks);
  void addSyntheticIdata();
  void sortBySectionOrder(std::vector<Chunk *> &chunks,
                          function_ref<int(const SectionChunk *)> priority);
  void fixPartialSectionChars(StringRef name, uint32_t chars);
  bool fixGnuImportChunks();
  void fixTlsAlignment(SymbolTable &symtab);
  PartialSection *createPartialSection(StringRef name, uint32_t outChars);
  PartialSection *findPartialSection(StringRef name, uint32_t outChars);
  void addRdataGroupChunks(StringRef name, Chunk *c);
  void addGroupChunk(OutputSection *sec, StringRef name, uint32_t chars,
                     Chunk *c);
  void addImportThunk(Chunk *c);
  Chunk *nextGroupChunk(Chunk *c);
  bool needsLinkExeGroupPadding();
  bool hasCrossSectionBranch();

  // link.exe starts every group at a 4-byte boundary in some ARM/ARM64 links
  // (see needsLinkExeGroupPadding), including its empty .edata group, which
  // edataPlaceholder stands in for.
  bool groupPad4 = false;
  Chunk *edataPlaceholder = nullptr;
  VolatileMetadataChunk *voltmdChunk = nullptr;
  // Whether we made the export tables (in link.exe's layout).
  bool syntheticEdata = false;
  bool reportedExtent = false;
  // The index of each input chunk in input order, computed on demand.
  llvm::DenseMap<Chunk *, size_t> inputOrder;
  // Empty chunks standing in for groups whose COMDATs were all discarded.
  llvm::DenseSet<Chunk *> groupPlaceholders;

  std::optional<coff_symbol16> createSymbol(Defined *d);
  size_t addEntryToStringTable(StringRef str);

  OutputSection *findSection(StringRef name);
  void addBaserels();
  void addBaserelBlocks(std::vector<Baserel> &v);
  bool hasAbsolutePdata() const;
  bool isNTRISCMachine() const;
  void embedLegacyPdata();
  // An Alpha, MIPS or PowerPC image whose exception directory holds NTUW
  // entries.
  bool ntuwImage = false;
  void orderAbsolutePdata(OutputSection *sec, std::vector<Baserel> &v);
  void createDynamicRelocs();

  uint32_t getSizeOfInitializedData();
  uint32_t getSizeOfUninitializedData();
  uint32_t getSectionSizeForHeader(OutputSection *s);

  void prepareLoadConfig();
  template <typename T>
  void prepareLoadConfig(SymbolTable &symtab, T *loadConfig);

  void printSummary();
  uint32_t getChunkFunctionPadding(const OutputSection *sec,
                                   const Chunk *c) const;

  std::unique_ptr<FileOutputBuffer> &buffer;
  std::map<PartialSectionKey, PartialSection *> partialSections;
  StringTableBuilder strtab;
  std::vector<llvm::object::coff_symbol16> outputSymtab;
  std::vector<ECCodeMapEntry> codeMap;
  IdataContents idata;
  Chunk *importTableStart = nullptr;
  uint64_t importTableSize = 0;
  Chunk *iatStart = nullptr;
  uint64_t iatSize = 0;
  DelayLoadContents delayIdata;
  bool setNoSEHCharacteristic = false;
  uint32_t tlsAlignment = 0;

  DebugDirectoryChunk *debugDirectory = nullptr;
  std::vector<std::pair<COFF::DebugType, Chunk *>> debugRecords;
  CVDebugRecordChunk *buildId = nullptr;
  ReproDebugRecordChunk *reproRecord = nullptr;
  llvm::DenseSet<const Chunk *> exportedCodeChunks;
  ArrayRef<uint8_t> sectionTable;

  // List of Arm64EC export thunks.
  std::vector<std::pair<Chunk *, Defined *>> exportThunks;

  uint64_t fileSize;
  uint32_t pointerToSymbolTable = 0;
  uint64_t sizeOfImage;
  uint64_t sizeOfHeaders;

  uint32_t dosStubSize;
  uint32_t coffHeaderOffset;
  uint32_t peHeaderOffset;
  uint32_t dataDirOffset64;

  OutputSection *textSec;
  OutputSection *wowthkSec;
  OutputSection *hexpthkSec;
  OutputSection *bssSec;
  OutputSection *rdataSec;
  OutputSection *buildidSec;
  OutputSection *cvinfoSec;
  OutputSection *dataSec;
  OutputSection *pdataSec;
  OutputSection *srdataSec = nullptr;
  OutputSection *sdataSec = nullptr;
  OutputSection *idataSec;
  OutputSection *edataSec;
  OutputSection *didatSec;
  // With /guard:cf, link.exe puts the delay-load IAT in a .didat section of
  // its own, so the delay-load helper can protect it.
  OutputSection *delayIatSec = nullptr;
  OutputSection *a64xrmSec;
  OutputSection *rsrcSec;
  OutputSection *relocSec;
  OutputSection *ctorsSec;
  OutputSection *dtorsSec;
  // Either .rdata section or .buildid section.
  OutputSection *debugInfoSec;

  // The range of .pdata sections in the output file.
  //
  // We need to keep track of the location of .pdata in whichever section it
  // gets merged into so that we can sort its contents and emit a correct data
  // directory entry for the exception table. This is also the case for some
  // other sections (such as .edata) but because the contents of those sections
  // are entirely linker-generated we can keep track of their locations using
  // the chunks that the linker creates. All .pdata chunks come from input
  // files, so we need to keep track of them separately.
  ChunkRange pdata;

  // x86_64 .pdata sections on ARM64EC/ARM64X targets.
  ChunkRange hybridPdata;

  // Sorted order of .pdata entries that hold absolute addresses (new index to
  // original index), fixed while base relocations are collected.
  std::vector<uint32_t> pdataOrder;

  // CHPE metadata symbol on ARM64C target.
  DefinedRegular *chpeSym = nullptr;

  COFFLinkerContext &ctx;
};
} // anonymous namespace

void lld::coff::writeResult(COFFLinkerContext &ctx) {
  llvm::TimeTraceScope timeScope("Write output(s)");
  Writer(ctx).run();
}

void OutputSection::addChunk(Chunk *c) {
  chunks.push_back(c);
}

void OutputSection::insertChunkAtStart(Chunk *c) {
  chunks.insert(chunks.begin(), c);
}

void OutputSection::setPermissions(uint32_t c) {
  header.Characteristics &= ~permMask;
  header.Characteristics |= c;
}

void OutputSection::merge(OutputSection *other) {
  chunks.insert(chunks.end(), other->chunks.begin(), other->chunks.end());
  other->chunks.clear();
  contribSections.insert(contribSections.end(), other->contribSections.begin(),
                         other->contribSections.end());
  other->contribSections.clear();

  // MS link.exe compatibility: when merging a code section into a data section,
  // mark the target section as a code section.
  if (other->header.Characteristics & IMAGE_SCN_CNT_CODE) {
    header.Characteristics |= IMAGE_SCN_CNT_CODE;
    header.Characteristics &=
        ~(IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_CNT_UNINITIALIZED_DATA);
  }
}

// Write the section header to a given buffer.
void OutputSection::writeHeaderTo(uint8_t *buf, bool isDebug) {
  auto *hdr = reinterpret_cast<coff_section *>(buf);
  *hdr = header;
  if (stringTableOff) {
    // If name is too long, write offset into the string table as a name.
    encodeSectionName(hdr->Name, stringTableOff);
  } else {
    assert(!isDebug || name.size() <= COFF::NameSize ||
           (hdr->Characteristics & IMAGE_SCN_MEM_DISCARDABLE) == 0);
    strncpy(hdr->Name, name.data(),
            std::min(name.size(), (size_t)COFF::NameSize));
  }
}

void OutputSection::addContributingPartialSection(PartialSection *sec) {
  contribSections.push_back(sec);
}

void OutputSection::splitECChunks() {
  llvm::stable_sort(chunks, [=](const Chunk *a, const Chunk *b) {
    return (a->getMachine() != ARM64) < (b->getMachine() != ARM64);
  });
}

// Check whether the target address S is in range from a relocation
// of type relType at address P.
bool Writer::isInRange(uint16_t relType, uint64_t s, uint64_t p, int margin,
                       MachineTypes machine) {
  if (machine == IMAGE_FILE_MACHINE_ALPHA ||
      machine == IMAGE_FILE_MACHINE_ALPHA64) {
    if (relType != IMAGE_REL_ALPHA_BRADDR)
      return true;
    int64_t diff = static_cast<int64_t>(s) - static_cast<int64_t>(p + 4);
    diff += diff < 0 ? -margin : margin;
    return isInt<23>(diff);
  } else if (machine == ARMNT) {
    int64_t diff = static_cast<int64_t>(s) - static_cast<int64_t>(p + 4);
    diff += diff < 0 ? -margin : margin;
    switch (relType) {
    case IMAGE_REL_ARM_BRANCH20T:
      return isInt<21>(diff);
    case IMAGE_REL_ARM_BRANCH24T:
    case IMAGE_REL_ARM_BLX23T:
      return isInt<25>(diff);
    default:
      return true;
    }
  } else if (isAnyArm64(machine)) {
    int64_t diff = AbsoluteDifference(s, p) + margin;
    switch (relType) {
    case IMAGE_REL_ARM64_BRANCH26:
      return isInt<28>(diff);
    case IMAGE_REL_ARM64_BRANCH19:
      return isInt<21>(diff);
    case IMAGE_REL_ARM64_BRANCH14:
      return isInt<16>(diff);
    default:
      return true;
    }
  } else if (machine == IMAGE_FILE_MACHINE_R4000) {
    if (relType != IMAGE_REL_MIPS_JMPADDR)
      return true;
    uint64_t base = ctx.config.imageBase;
    uint64_t pVA = base + p + 4;
    uint64_t sVA = base + s;
    if ((pVA & 0xf0000000ULL) != (sVA & 0xf0000000ULL))
      return false;
    if (margin > 0) {
      uint64_t pEnd = pVA + margin;
      uint64_t sEnd = sVA + margin;
      if ((pEnd & 0xf0000000ULL) != (sEnd & 0xf0000000ULL))
        return false;
    }
    return true;
  } else if (machine == IMAGE_FILE_MACHINE_POWERPC) {
    if ((relType & IMAGE_REL_PPC_TYPEMASK) != IMAGE_REL_PPC_REL24)
      return true;
    int64_t diff = static_cast<int64_t>(s) - static_cast<int64_t>(p);
    diff += diff < 0 ? -margin : margin;
    return isInt<26>(diff);
  } else if (machine == IMAGE_FILE_MACHINE_IA64) {
    if (relType != IMAGE_REL_IA64_PCREL21B &&
        relType != IMAGE_REL_IA64_PCREL21M &&
        relType != IMAGE_REL_IA64_PCREL21F)
      return true;
    int64_t diff = static_cast<int64_t>(s) - static_cast<int64_t>(p & ~3ULL);
    diff += diff < 0 ? -margin : margin;
    return isInt<25>(diff);
  } else {
    return true;
  }
}

// Return the last thunk for the given target if it is in range,
// or create a new one.
std::pair<Defined *, bool>
Writer::getThunk(DenseMap<std::pair<uint64_t, int64_t>, Defined *> &lastThunks,
                 Defined *target, int64_t addend, uint64_t p, uint16_t type,
                 int margin, MachineTypes machine) {
  Defined *&lastThunk = lastThunks[{target->getRVA(), addend}];
  if (lastThunk) {
    uint64_t lastThunkRVA = lastThunk->getRVA();
    if (machine == IMAGE_FILE_MACHINE_ALPHA ||
        machine == IMAGE_FILE_MACHINE_ALPHA64 ||
        machine == IMAGE_FILE_MACHINE_R4000 ||
        machine == IMAGE_FILE_MACHINE_POWERPC ||
        machine == IMAGE_FILE_MACHINE_IA64 || machine == ARMNT)
      lastThunkRVA = static_cast<uint32_t>(lastThunkRVA + addend);
    if (isInRange(type, lastThunkRVA, p, margin, machine))
      return {lastThunk, false};
  }
  Chunk *c;
  if (machine == IMAGE_FILE_MACHINE_ALPHA) {
    c = make<RangeExtensionThunkAlpha>(ctx, target, addend);
  } else if (machine == IMAGE_FILE_MACHINE_ALPHA64) {
    c = make<RangeExtensionThunkAlpha64>(ctx, target, addend);
  } else if (machine == IMAGE_FILE_MACHINE_R4000) {
    c = make<RangeExtensionThunkMIPS>(ctx, target, addend);
  } else if (machine == IMAGE_FILE_MACHINE_POWERPC) {
    c = make<RangeExtensionThunkPPC>(target, addend);
  } else if (machine == IMAGE_FILE_MACHINE_IA64) {
    c = make<RangeExtensionThunkIA64>(target, addend);
  } else {
    switch (getMachineArchType(machine)) {
    case Triple::thumb:
      c = make<RangeExtensionThunkARM>(ctx, target, addend);
      break;
    case Triple::aarch64:
      c = make<RangeExtensionThunkARM64>(machine, target);
      break;
    default:
      llvm_unreachable("Unexpected architecture");
    }
  }
  // Alpha, MIPS, PPC, IA-64 and ARM input branches carry their source addend
  // (inline or via trailing ADDEND). Bias the synthetic symbol by -A so
  // relocating the branch reaches the thunk itself; the thunk then jumps to
  // the original S + A destination.
  bool hasEncodedAddend = machine == IMAGE_FILE_MACHINE_ALPHA ||
                          machine == IMAGE_FILE_MACHINE_ALPHA64 ||
                          machine == IMAGE_FILE_MACHINE_R4000 ||
                          machine == IMAGE_FILE_MACHINE_POWERPC ||
                          machine == IMAGE_FILE_MACHINE_IA64 ||
                          machine == ARMNT;
  uint32_t symbolOffset = hasEncodedAddend ? uint32_t(-addend) : 0;
  Defined *d = make<DefinedSynthetic>("range_extension_thunk", c, symbolOffset);
  lastThunk = d;
  return {d, true};
}

// This checks all relocations, and for any relocation which isn't in range
// it adds a thunk after the section chunk that contains the relocation.
// If the latest thunk for the specific target is in range, that is used
// instead of creating a new thunk. All range checks are done with the
// specified margin, to make sure that relocations that originally are in
// range, but only barely, also get thunks - in case other added thunks makes
// the target go out of range.
//
// After adding thunks, we verify that all relocations are in range (with
// no extra margin requirements). If this failed, we restart (throwing away
// the previously created thunks) and retry with a wider margin.
bool Writer::createThunks(OutputSection *os, int margin, bool exact) {
  bool addressesChanged = false;
  DenseMap<std::pair<uint64_t, int64_t>, Defined *> lastThunks;
  DenseMap<std::pair<ObjFile *, Defined *>, uint32_t> localSymtabIndices;
  auto &thunkSymtabIndices =
      exact ? rangeThunkSymtabIndices : localSymtabIndices;
  size_t thunksSize = 0;
  // Append thunks without repeatedly shifting the remaining chunks.
  std::vector<Chunk *> newChunks;
  newChunks.reserve(os->chunks.size());
  for (size_t i = 0, e = os->chunks.size(); i != e; ++i) {
    Chunk *c = os->chunks[i];
    size_t scStartPos = newChunks.size();
    newChunks.push_back(c);
    SectionChunk *sc = dyn_cast<SectionChunk>(c);
    if (!sc) {
      auto chunk = cast<NonSectionChunk>(c);
      if (uint32_t size = chunk->extendRanges()) {
        thunksSize += size;
        addressesChanged = true;
      }
      continue;
    }
    MachineTypes machine = sc->getMachine();
    SmallVector<Chunk *, 4> preThunks;
    DenseMap<std::pair<uint64_t, int64_t>, Defined *> preLastThunks;

    // link.exe shares a thunk only among the branches of the section it
    // follows. Those include the thunks this section got in earlier passes,
    // which follow it in os->chunks; this pass's thunks go to newChunks.
    if (exact) {
      lastThunks.clear();
      for (size_t j = i + 1; j != os->chunks.size(); ++j) {
        auto it = rangeThunks.find(os->chunks[j]);
        if (it == rangeThunks.end())
          break;
        lastThunks[{it->second.target->getRVA(), it->second.addend}] =
            it->second.sym;
      }
    }

    // Try to get a good enough estimate of where new thunks will be placed.
    // Offset this by the size of the new thunks added so far, to make the
    // estimate slightly better.
    size_t thunkInsertionRVA = sc->getRVA() + sc->getSize() + thunksSize;
    ObjFile *file = sc->file;
    std::vector<std::pair<uint32_t, uint32_t>> relocReplacements;
    ArrayRef<coff_relocation> originalRelocs =
        file->getCOFFObj()->getRelocations(sc->header);
    for (size_t j = 0, e = originalRelocs.size(); j < e; ++j) {
      const coff_relocation &rel = originalRelocs[j];
      if ((machine == IMAGE_FILE_MACHINE_ALPHA ||
           machine == IMAGE_FILE_MACHINE_ALPHA64) &&
          rel.Type != IMAGE_REL_ALPHA_BRADDR)
        continue;
      if (machine == IMAGE_FILE_MACHINE_R4000 &&
          rel.Type != IMAGE_REL_MIPS_JMPADDR)
        continue;
      if (machine == IMAGE_FILE_MACHINE_POWERPC) {
        uint16_t type = rel.Type & IMAGE_REL_PPC_TYPEMASK;
        if (type == IMAGE_REL_PPC_PAIR || type == IMAGE_REL_PPC_IMGLUE)
          continue;
      }
      if (machine == IMAGE_FILE_MACHINE_IA64 &&
          rel.Type != IMAGE_REL_IA64_PCREL21B &&
          rel.Type != IMAGE_REL_IA64_PCREL21M &&
          rel.Type != IMAGE_REL_IA64_PCREL21F)
        continue;
      Symbol *relocTarget = file->getSymbol(rel.SymbolTableIndex);

      // The estimate of the source address P should be pretty accurate,
      // but we don't know whether the target Symbol address should be
      // offset by thunksSize or not (or by some of thunksSize but not all of
      // it), giving us some uncertainty once we have added one thunk.
      uint64_t p = sc->getRVA() + rel.VirtualAddress + thunksSize;

      Defined *sym = dyn_cast_or_null<Defined>(relocTarget);
      if (!sym)
        continue;
      // Thumb branches to absolute symbols are diagnosed when relocating.
      if (machine == ARMNT && isa<DefinedAbsolute>(sym))
        continue;

      int64_t addend = 0;
      if ((machine == IMAGE_FILE_MACHINE_ALPHA ||
           machine == IMAGE_FILE_MACHINE_ALPHA64) &&
          rel.Type == IMAGE_REL_ALPHA_BRADDR)
        addend = sc->getAlphaBranchAddend(rel);
      else if (machine == IMAGE_FILE_MACHINE_R4000 &&
               rel.Type == IMAGE_REL_MIPS_JMPADDR)
        addend = sc->getMipsJmpAddrAddend(rel);
      else if (machine == IMAGE_FILE_MACHINE_POWERPC &&
               (rel.Type & IMAGE_REL_PPC_TYPEMASK) == IMAGE_REL_PPC_REL24)
        addend = sc->getPPCBranchAddend(rel);
      else if (machine == IMAGE_FILE_MACHINE_IA64)
        addend = sc->getIA64BranchAddend(rel, originalRelocs);
      else if (machine == ARMNT &&
               rel.VirtualAddress + 4 <= sc->getContents().size())
        addend = getARMBranchAddend(
            rel.Type, sc->getContents().data() + rel.VirtualAddress);
      uint64_t s = static_cast<uint32_t>(sym->getRVA() + addend);

      // A target in the relocation's own chunk needs no margin: thunks are
      // only inserted between chunks, so this distance cannot change.
      if (auto *dr = dyn_cast<DefinedRegular>(sym))
        if (dr->getChunk() == sc &&
            isInRange(rel.Type, s, sc->getRVA() + rel.VirtualAddress, 0,
                      machine))
          continue;

      if (isInRange(rel.Type, s, p, margin, machine))
        continue;

      // For MIPS, a chunk may itself straddle a 256 MB segment boundary so
      // that a thunk placed after sc lies in the next segment while a thunk
      // placed before sc stays in the caller's segment.
      bool placeBefore = false;
      if (machine == IMAGE_FILE_MACHINE_R4000) {
        uint64_t base = ctx.config.imageBase;
        uint64_t callerSeg = (base + p + 4) & 0xf0000000ULL;
        uint64_t afterSeg = (base + thunkInsertionRVA) & 0xf0000000ULL;
        if (callerSeg != afterSeg) {
          uint64_t beforeRVA = sc->getRVA() + thunksSize;
          uint64_t beforeSeg = (base + beforeRVA) & 0xf0000000ULL;
          if (callerSeg == beforeSeg)
            placeBefore = true;
          else
            continue;
        }
      }

      // If the target isn't in range, hook it up to an existing or new thunk.
      auto &thunkMap = placeBefore ? preLastThunks : lastThunks;
      auto [thunk, wasNew] =
          getThunk(thunkMap, sym, addend, p, rel.Type, margin, machine);
      if (wasNew) {
        Chunk *thunkChunk = thunk->getChunk();
        if (exact)
          rangeThunks[thunkChunk] = {thunk, sym, addend};
        if (placeBefore) {
          thunkChunk->setRVA(sc->getRVA() + thunksSize);
          preThunks.push_back(thunkChunk);
        } else {
          thunkChunk->setRVA(
              thunkInsertionRVA); // Estimate of where it will be located.
          newChunks.push_back(thunkChunk);
        }
        thunksSize += thunkChunk->getSize();
        thunkInsertionRVA += thunkChunk->getSize();
        addressesChanged = true;
      }

      // To redirect the relocation, add a symbol to the parent object file's
      // symbol table, and replace the relocation symbol table index with the
      // new index.
      auto insertion = thunkSymtabIndices.insert({{file, thunk}, ~0U});
      uint32_t &thunkSymbolIndex = insertion.first->second;
      if (insertion.second)
        thunkSymbolIndex = file->addRangeThunkSymbol(thunk);
      relocReplacements.emplace_back(j, thunkSymbolIndex);
    }

    if (!preThunks.empty())
      newChunks.insert(newChunks.begin() + scStartPos, preThunks.begin(),
                       preThunks.end());

    // Get a writable copy of this section's relocations so they can be
    // modified. If the relocations point into the object file, allocate new
    // memory. Otherwise, this must be previously allocated memory that can be
    // modified in place.
    ArrayRef<coff_relocation> curRelocs = sc->getRelocs();
    MutableArrayRef<coff_relocation> newRelocs;
    if (originalRelocs.data() == curRelocs.data()) {
      newRelocs = MutableArrayRef(
          bAlloc().Allocate<coff_relocation>(originalRelocs.size()),
          originalRelocs.size());
    } else {
      newRelocs = MutableArrayRef(
          const_cast<coff_relocation *>(curRelocs.data()), curRelocs.size());
    }

    // Copy each relocation, but replace the symbol table indices which need
    // thunks.
    auto nextReplacement = relocReplacements.begin();
    auto endReplacement = relocReplacements.end();
    for (size_t i = 0, e = originalRelocs.size(); i != e; ++i) {
      newRelocs[i] = originalRelocs[i];
      if (nextReplacement != endReplacement && nextReplacement->first == i) {
        newRelocs[i].SymbolTableIndex = nextReplacement->second;
        ++nextReplacement;
      }
    }

    sc->setRelocs(newRelocs);
  }
  os->chunks.swap(newChunks);
  return addressesChanged;
}

// Create a code map for CHPE metadata.
void Writer::createECCodeMap() {
  if (!ctx.symtab.isEC())
    return;

  // Clear the map in case we were're recomputing the map after adding
  // a range extension thunk.
  codeMap.clear();

  std::optional<chpe_range_type> lastType;
  Chunk *first, *last;

  auto closeRange = [&]() {
    if (lastType) {
      codeMap.push_back({first, last, *lastType});
      lastType.reset();
    }
  };

  for (OutputSection *sec : ctx.outputSections) {
    for (Chunk *c : sec->chunks) {
      // Skip empty section chunks. MS link.exe does not seem to do that and
      // generates empty code ranges in some cases.
      if (isa<SectionChunk>(c) && !c->getSize())
        continue;

      std::optional<chpe_range_type> chunkType = c->getArm64ECRangeType();
      if (chunkType != lastType) {
        closeRange();
        first = c;
        lastType = chunkType;
      }
      last = c;
    }
  }

  closeRange();

  Symbol *tableCountSym = ctx.symtab.findUnderscore("__hybrid_code_map_count");
  cast<DefinedAbsolute>(tableCountSym)->setVA(codeMap.size());
}

// Verify that all relocations are in range, with no extra margin requirements.
bool Writer::verifyRanges(const std::vector<Chunk *> chunks) {
  for (Chunk *c : chunks) {
    SectionChunk *sc = dyn_cast<SectionChunk>(c);
    if (!sc) {
      if (!cast<NonSectionChunk>(c)->verifyRanges())
        return false;
      continue;
    }
    MachineTypes machine = sc->getMachine();

    ArrayRef<coff_relocation> relocs = sc->getRelocs();
    for (const coff_relocation &rel : relocs) {
      if ((machine == IMAGE_FILE_MACHINE_ALPHA ||
           machine == IMAGE_FILE_MACHINE_ALPHA64) &&
          rel.Type != IMAGE_REL_ALPHA_BRADDR)
        continue;
      if (machine == IMAGE_FILE_MACHINE_R4000 &&
          rel.Type != IMAGE_REL_MIPS_JMPADDR)
        continue;
      if (machine == IMAGE_FILE_MACHINE_POWERPC) {
        uint16_t type = rel.Type & IMAGE_REL_PPC_TYPEMASK;
        if (type == IMAGE_REL_PPC_PAIR || type == IMAGE_REL_PPC_IMGLUE)
          continue;
      }
      if (machine == IMAGE_FILE_MACHINE_IA64 &&
          rel.Type != IMAGE_REL_IA64_PCREL21B &&
          rel.Type != IMAGE_REL_IA64_PCREL21M &&
          rel.Type != IMAGE_REL_IA64_PCREL21F)
        continue;
      Symbol *relocTarget = sc->file->getSymbol(rel.SymbolTableIndex);

      Defined *sym = dyn_cast_or_null<Defined>(relocTarget);
      if (!sym)
        continue;
      if (machine == ARMNT && isa<DefinedAbsolute>(sym))
        continue;

      uint64_t p = sc->getRVA() + rel.VirtualAddress;
      int64_t addend = 0;
      if ((machine == IMAGE_FILE_MACHINE_ALPHA ||
           machine == IMAGE_FILE_MACHINE_ALPHA64) &&
          rel.Type == IMAGE_REL_ALPHA_BRADDR)
        addend = sc->getAlphaBranchAddend(rel);
      else if (machine == IMAGE_FILE_MACHINE_R4000 &&
               rel.Type == IMAGE_REL_MIPS_JMPADDR)
        addend = sc->getMipsJmpAddrAddend(rel);
      else if (machine == IMAGE_FILE_MACHINE_POWERPC &&
               (rel.Type & IMAGE_REL_PPC_TYPEMASK) == IMAGE_REL_PPC_REL24)
        addend = sc->getPPCBranchAddend(rel);
      else if (machine == IMAGE_FILE_MACHINE_IA64)
        addend = sc->getIA64BranchAddend(rel);
      else if (machine == ARMNT &&
               rel.VirtualAddress + 4 <= sc->getContents().size())
        addend = getARMBranchAddend(
            rel.Type, sc->getContents().data() + rel.VirtualAddress);
      uint64_t s = static_cast<uint32_t>(sym->getRVA() + addend);

      if (!isInRange(rel.Type, s, p, 0, machine))
        return false;
    }
  }
  return true;
}

// Assign addresses and add thunks if necessary.
void Writer::finalizeAddresses() {
  assignAddresses();
  if (ctx.config.machine != IMAGE_FILE_MACHINE_ALPHA &&
      ctx.config.machine != IMAGE_FILE_MACHINE_ALPHA64 &&
      ctx.config.machine != IMAGE_FILE_MACHINE_R4000 &&
      ctx.config.machine != ARMNT && !isAnyArm64(ctx.config.machine) &&
      ctx.config.machine != IMAGE_FILE_MACHINE_POWERPC &&
      ctx.config.machine != IMAGE_FILE_MACHINE_IA64)
    return;

  // Base relocation blocks are laid out with the other sections and may grow
  // as thunks are added; leave them out of the thunk count.
  size_t origNumChunks = 0;
  for (OutputSection *sec : ctx.outputSections) {
    sec->origChunks = sec->chunks;
    if (sec != relocSec)
      origNumChunks += sec->chunks.size();
  }

  int pass = 0;
  // link.exe only adds thunks for branches that are out of range; when the
  // added thunks push further branches out of range, it adds more. Elsewhere,
  // thunks are added with a margin and the margin grows if that fails.
  // If exact-mode thunks fail to converge within 5 passes, fall back to a
  // growing nonzero margin.
  bool exact = useExactThunks();
  int margin = exact ? 0 : 1024 * 100;
  while (true) {
    llvm::TimeTraceScope timeScope2("Add thunks pass");

    // First check whether we need thunks at all, or if the previous pass of
    // adding them turned out ok.
    bool rangesOk = true;
    size_t numChunks = 0;
    {
      llvm::TimeTraceScope timeScope3("Verify ranges");
      for (OutputSection *sec : ctx.outputSections) {
        if (!verifyRanges(sec->chunks)) {
          rangesOk = false;
          break;
        }
        if (sec != relocSec)
          numChunks += sec->chunks.size();
      }
    }
    if (rangesOk) {
      if (pass > 0)
        Log(ctx) << "Added " << (numChunks - origNumChunks) << " thunks with "
                 << "margin " << margin << " in " << pass << " passes";
      return;
    }

    if (pass >= 10)
      Fatal(ctx) << "adding thunks hasn't converged after " << pass
                 << " passes";

    if (pass > 0 && (!exact || pass >= 5)) {
      // If the previous pass didn't work out, reset everything back to the
      // original conditions before retrying with a wider margin. This should
      // ideally never happen under real circumstances.
      if (exact) {
        exact = false;
        rangeThunks.clear();
        rangeThunkSymtabIndices.clear();
        margin = 1024 * 100;
      } else {
        margin *= 2;
      }
      for (OutputSection *sec : ctx.outputSections)
        sec->chunks = sec->origChunks;
    }

    // Try adding thunks everywhere where it is needed, with a margin
    // to avoid things going out of range due to the added thunks.
    bool addressesChanged = false;
    {
      llvm::TimeTraceScope timeScope3("Create thunks");
      for (OutputSection *sec : ctx.outputSections)
        addressesChanged |= createThunks(sec, margin, exact);
    }
    // If the verification above thought we needed thunks, we should have
    // added some. On MIPS, a single monolithic chunk spanning > 256 MB may
    // have no reachable thunk boundary; return so relocation application
    // diagnoses the 256 MB boundary crossing cleanly.
    if (!addressesChanged) {
      assert(ctx.config.machine == IMAGE_FILE_MACHINE_R4000);
      return;
    }

    // Recalculate the layout for the whole image (and verify the ranges at
    // the start of the next round).
    assignAddresses();

    pass++;
  }
}

void Writer::writePEChecksum() {
  if (!ctx.config.writeCheckSum) {
    return;
  }

  llvm::TimeTraceScope timeScope("PE checksum");

  // https://docs.microsoft.com/en-us/windows/win32/debug/pe-format#checksum
  uint32_t *buf = (uint32_t *)buffer->getBufferStart();
  uint32_t size = (uint32_t)(buffer->getBufferSize());

  pe32_header *peHeader = (pe32_header *)((uint8_t *)buf + coffHeaderOffset +
                                          sizeof(coff_file_header));

  uint64_t sum = 0;
  uint32_t count = size;
  ulittle16_t *addr = (ulittle16_t *)buf;

  // The PE checksum algorithm, implemented as suggested in RFC1071
  while (count > 1) {
    sum += *addr++;
    count -= 2;
  }

  // Add left-over byte, if any
  if (count > 0)
    sum += *(unsigned char *)addr;

  // Fold 32-bit sum to 16 bits
  while (sum >> 16) {
    sum = (sum & 0xffff) + (sum >> 16);
  }

  sum += size;
  peHeader->CheckSum = sum;
}

// The main function of the writer.
void Writer::run() {
  {
    llvm::TimeTraceScope timeScope("Write PE");
    ScopedTimer t1(ctx.codeLayoutTimer);

    calculateStubDependentSizes();
    if (ctx.config.machine == ARM64X)
      ctx.dynamicRelocs = make<DynamicRelocsChunk>();
    createImportTables();
    ntuwImage = isNTRISCMachine() &&
                llvm::any_of(ctx.objFileInstances,
                             [](ObjFile *f) { return f->usesNTUW; });
    ctx.ntuwImage = ntuwImage;
    // An NT 4.0 loader reads the exception directory as 20-byte entries.
    const Configuration &cfg = ctx.config;
    if (ntuwImage && (cfg.majorSubsystemVersion < 5 || cfg.majorOSVersion < 5))
      Warn(ctx) << "the image targets Windows NT "
                << std::min(cfg.majorSubsystemVersion, cfg.majorOSVersion)
                << ".x but holds NTUW unwind tables, which that system "
                   "cannot read; build its objects for MSVC 12.0 or earlier "
                   "(for example -target mipsel-pc-windows-msvc12.0)";
    createSections();
    if (ntuwImage)
      embedLegacyPdata();
    appendImportThunks();
    // Import thunks must be added before the Control Flow Guard tables are
    // added.
    createMiscChunks();
    createExportTable();
    if (ctx.config.exportPadMin) {
      ctx.forEachActiveSymtab([&](SymbolTable &symtab) {
        for (const Export &e : symtab.exports) {
          if (e.data || !e.sym)
            continue;
          if (Defined *def = e.sym->getDefined()) {
            if (Chunk *c = def->getChunk()) {
              exportedCodeChunks.insert(c);
              if (auto *thunk = dyn_cast<ECExportThunkChunk>(c))
                if (thunk->target && thunk->target->getChunk())
                  exportedCodeChunks.insert(thunk->target->getChunk());
            }
          }
        }
      });
    }
    mergeSections();
    setSectionPermissions();
    sortSectionsLikeLinkExe();
    if (!ctx.config.linkExeLayout())
      sortSectionsByRank();
    sortECChunks();
    appendECImportTables();
    createDynamicRelocs();
    removeUnusedSections();
    layoutSections();
    populateVolatileMetadata();
    finalizeAddresses();
    if (ctx.config.machine == IMAGE_FILE_MACHINE_ALPHA ||
        ctx.config.machine == IMAGE_FILE_MACHINE_ALPHA64) {
      for (OutputSection *sec : ctx.outputSections) {
        if (sec->name != ".sdata" || sec->getVirtualSize() == 0)
          continue;
        uint32_t start = sec->getRVA();
        uint32_t end = start + sec->getVirtualSize();
        if (!ctx.alphaGlobalPointerRVA) {
          ctx.alphaSmallDataStartRVA = start;
          ctx.alphaSmallDataEndRVA = end;
          ctx.alphaGlobalPointerRVA = 0;
        } else {
          ctx.alphaSmallDataStartRVA =
              std::min(ctx.alphaSmallDataStartRVA, start);
          ctx.alphaSmallDataEndRVA = std::max(ctx.alphaSmallDataEndRVA, end);
        }
      }
      if (ctx.alphaGlobalPointerRVA)
        ctx.alphaGlobalPointerRVA =
            ((uint64_t(ctx.alphaSmallDataStartRVA) +
              ctx.alphaSmallDataEndRVA) /
             2) &
            ~uint64_t(7);
    } else if (ctx.config.machine == IMAGE_FILE_MACHINE_R4000) {
      if (auto *gp = dyn_cast_or_null<Defined>(ctx.symtab.find("_gp"))) {
        if (gp->getChunk() || isa<DefinedAbsolute>(gp))
          ctx.mipsGlobalPointerRVA = gp->getRVA();
      }
    } else if (ctx.config.machine == IMAGE_FILE_MACHINE_IA64) {
      if (auto *gp = dyn_cast_or_null<Defined>(ctx.symtab.find("_gp"))) {
        if (gp->getChunk() || isa<DefinedAbsolute>(gp))
          ctx.ia64GlobalPointerRVA = gp->getRVA();
      }
    }
    removeEmptySections();
    assignOutputSectionIndices();
    setECSymbols();
    createSymbolAndStringTable();

    if (fileSize > UINT32_MAX)
      Fatal(ctx) << "image size (" << fileSize << ") "
                 << "exceeds maximum allowable size (" << UINT32_MAX << ")";

    openFile(ctx.config.outputFile);
    if (ctx.config.is64()) {
      writeHeader<pe32plus_header>();
    } else {
      writeHeader<pe32_header>();
    }
    writeSections();
    prepareLoadConfig();
    sortExceptionTables();

    // Fix up the alignment in the TLS Directory's characteristic field,
    // if a specific alignment value is needed
    if (tlsAlignment)
      ctx.forEachSymtab([&](SymbolTable &symtab) { fixTlsAlignment(symtab); });
  }

  if (!ctx.config.pdbPath.empty() && ctx.config.debug) {
    assert(buildId);
    createPDB(ctx, sectionTable, buildId->buildId,
              ArrayRef<uint8_t>(buffer->getBufferStart(),
                                buffer->getBufferSize()));
  }
  writeBuildId();

  writeLLDMapFile(ctx);
  writeMapFile(ctx);

  writePEChecksum();

  printSummary();

  if (errorCount())
    return;

  llvm::TimeTraceScope timeScope("Commit PE to disk");
  ScopedTimer t2(ctx.outputCommitTimer);
  if (auto e = buffer->commit())
    Fatal(ctx) << "failed to write output '" << buffer->getPath()
               << "': " << toString(std::move(e));
}

static StringRef getOutputSectionName(StringRef name, bool isMinGW) {
  StringRef s = name.split('$').first;
  if (!isMinGW)
    return s;

  // Treat a later period as a separator for MinGW, for sections like
  // ".ctors.01234".
  return s.substr(0, s.find('.', 1));
}

// For /order.
void Writer::sortBySectionOrder(
    std::vector<Chunk *> &chunks,
    function_ref<int(const SectionChunk *)> priority) {
  auto getPriority = [=](const Chunk *c) {
    if (auto *sec = dyn_cast<SectionChunk>(c))
      if (sec->sym)
        return priority(sec);
    return 0;
  };

  llvm::stable_sort(chunks, [=](const Chunk *a, const Chunk *b) {
    return getPriority(a) < getPriority(b);
  });
}

// Change the characteristics of existing PartialSections that belong to the
// section Name to Chars.
void Writer::fixPartialSectionChars(StringRef name, uint32_t chars) {
  for (auto it : partialSections) {
    PartialSection *pSec = it.second;
    StringRef curName = pSec->name;
    if (!curName.consume_front(name) ||
        (!curName.empty() && !curName.starts_with("$")))
      continue;
    if (pSec->characteristics == chars)
      continue;
    PartialSection *destSec = createPartialSection(pSec->name, chars);
    destSec->chunks.insert(destSec->chunks.end(), pSec->chunks.begin(),
                           pSec->chunks.end());
    pSec->chunks.clear();
  }
}

// Sort concrete section chunks from GNU import libraries.
//
// GNU binutils doesn't use short import files, but instead produces import
// libraries that consist of object files, with section chunks for the .idata$*
// sections. These are linked just as regular static libraries. Each import
// library consists of one header object, one object file for every imported
// symbol, and one trailer object. In order for the .idata tables/lists to
// be formed correctly, the section chunks within each .idata$* section need
// to be grouped by library, and sorted alphabetically within each library
// (which makes sure the header comes first and the trailer last).
bool Writer::fixGnuImportChunks() {
  uint32_t rdata = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;

  // Make sure all .idata$* section chunks are mapped as RDATA in order to
  // be sorted into the same sections as our own synthesized .idata chunks.
  fixPartialSectionChars(".idata", rdata);

  auto getImportDescriptorName = [](ObjFile *file, SectionChunk *chunk =
                                                       nullptr) -> StringRef {
    for (Symbol *sym : file->getSymbols()) {
      if (!sym)
        continue;
      StringRef name = sym->getName();
      if (!name.consume_front("__IMPORT_DESCRIPTOR_"))
        continue;
      if (chunk) {
        auto *d = dyn_cast<DefinedRegular>(sym);
        if (!d || d->getChunk() != chunk)
          continue;
      }
      return name;
    }
    return StringRef();
  };

  auto isNullThunkObject = [](ObjFile *file) {
    for (Symbol *sym : file->getSymbols()) {
      if (!sym || !isa<Defined>(sym))
        continue;
      StringRef name = sym->getName();
      if (name.starts_with("\x7f") && name.ends_with("_NULL_THUNK_DATA"))
        return true;
    }
    return false;
  };

  auto getNullThunkDllName = [](ObjFile *file) -> StringRef {
    for (Symbol *sym : file->getSymbols()) {
      if (!sym || !isa<Defined>(sym))
        continue;
      StringRef name = sym->getName();
      if (name.consume_front("\x7f") &&
          name.consume_back("_NULL_THUNK_DATA"))
        return name;
    }
    return StringRef();
  };

  auto getImportDllName = [&](ObjFile *file) -> StringRef {
    if (StringRef name = getImportDescriptorName(file); !name.empty())
      return name;
    return getNullThunkDllName(file);
  };

  bool hasIdata = false;
  // Sort all .idata$* chunks, grouping chunks from the same library,
  // with alphabetical ordering of the object files within a library.
  for (auto it : partialSections) {
    PartialSection *pSec = it.second;
    if (!pSec->name.starts_with(".idata"))
      continue;

    if (!pSec->chunks.empty())
      hasIdata = true;
    bool isThunkList = pSec->name == ".idata$4" || pSec->name == ".idata$5";
    llvm::stable_sort(pSec->chunks, [&](Chunk *s, Chunk *t) {
      SectionChunk *sc1 = dyn_cast<SectionChunk>(s);
      SectionChunk *sc2 = dyn_cast<SectionChunk>(t);
      if (!sc1 || !sc2) {
        // if SC1, order them ascending. If SC2 or both null,
        // S is not less than T.
        return sc1 != nullptr;
      }

      if (isThunkList) {
        StringRef dll1 = getImportDllName(sc1->file);
        StringRef dll2 = getImportDllName(sc2->file);
        if (!dll1.empty() && !dll2.empty()) {
          if (dll1 != dll2)
            return dll1 < dll2;
          bool null1 = isNullThunkObject(sc1->file);
          bool null2 = isNullThunkObject(sc2->file);
          if (null1 != null2)
            return !null1;
        }
      }

      // Make a string with "libraryname/objectfile" for sorting, achieving
      // both grouping by library and sorting of objects within a library,
      // at once.
      std::string key1 =
          (sc1->file->parentName + "/" + sc1->file->getName()).str();
      std::string key2 =
          (sc2->file->parentName + "/" + sc2->file->getName()).str();
      return key1 < key2;
    });
  }

  DenseMap<StringRef, SectionChunk *> firstLookups;
  DenseMap<StringRef, SectionChunk *> firstAddresses;

  // Old COFF import libraries use descriptor relocations against section
  // symbols named .idata$4/.idata$5. Retarget those local references to the
  // first real thunk for the descriptor's DLL; the *_NULL_THUNK_DATA chunk is
  // only the terminator and must not become the descriptor's table start.
  for (auto it : partialSections) {
    PartialSection *pSec = it.second;
    DenseMap<StringRef, SectionChunk *> *firstChunk = nullptr;
    if (pSec->name == ".idata$4")
      firstChunk = &firstLookups;
    else if (pSec->name == ".idata$5")
      firstChunk = &firstAddresses;
    else
      continue;

    for (Chunk *c : pSec->chunks) {
      auto *sc = dyn_cast<SectionChunk>(c);
      if (!sc || isNullThunkObject(sc->file))
        continue;
      StringRef dll = getImportDescriptorName(sc->file);
      if (!dll.empty())
        firstChunk->try_emplace(dll, sc);
    }
  }

  auto retargetIdataSectionSymbol = [](SectionChunk *sc, StringRef name,
                                       SectionChunk *target) {
    for (Symbol *&sym : sc->file->getMutableSymbols())
      if (sym && (isa<Undefined>(sym) || isa<DefinedCOFF>(sym)) &&
          sym->getName() == name)
        sym = make<DefinedSynthetic>(name, target);
  };

  for (auto it : partialSections) {
    PartialSection *pSec = it.second;
    if (pSec->name != ".idata$2")
      continue;
    for (Chunk *c : pSec->chunks) {
      auto *sc = dyn_cast<SectionChunk>(c);
      if (!sc)
        continue;
      StringRef dll = getImportDescriptorName(sc->file, sc);
      if (dll.empty())
        continue;
      if (SectionChunk *lookup = firstLookups.lookup(dll))
        retargetIdataSectionSymbol(sc, ".idata$4", lookup);
      if (SectionChunk *address = firstAddresses.lookup(dll))
        retargetIdataSectionSymbol(sc, ".idata$5", address);
    }
  }
  return hasIdata;
}

// Add generated idata chunks, for imported symbols and DLLs, and a
// terminator in .idata$2.
void Writer::addSyntheticIdata() {
  uint32_t rdata = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
  idata.create(ctx);

  // Add the .idata content in the right section groups, to allow
  // chunks from other linked in object files to be grouped together.
  // See Microsoft PE/COFF spec 5.4 for details.
  auto add = [&](StringRef n, std::vector<Chunk *> &v) {
    // An empty group would show up as a zero-chunk COFF group in the PDB.
    if (v.empty())
      return;
    PartialSection *pSec = createPartialSection(n, rdata);
    pSec->chunks.insert(pSec->chunks.end(), v.begin(), v.end());
  };

  // The loader assumes a specific order of data.
  // Add each type in the correct order.
  add(".idata$2", idata.dirs);
  add(".idata$4", idata.lookups);
  add(".idata$5", idata.addresses);
  if (!idata.hints.empty())
    add(".idata$6", idata.hints);
  add(".idata$7", idata.dllNames);
  if (!idata.auxIat.empty())
    add(".idata$9", idata.auxIat);
  if (!idata.auxIatCopy.empty())
    add(".idata$a", idata.auxIatCopy);
}

void Writer::appendECImportTables() {
  if (!isArm64EC(ctx.config.machine)) {
    // link.exe places the IAT at the start of .rdata.
    const uint32_t rdata = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
    PartialSection *iat = findPartialSection(".idata$5", rdata);
    if (!ctx.config.linkExeLayout() || !iat || iat->chunks.empty())
      return;
    for (OutputSection *sec : ctx.outputSections) {
      auto &chunks = sec->chunks;
      auto first = llvm::find(chunks, iat->chunks.front());
      if (first == chunks.end())
        continue;
      if (size_t(chunks.end() - first) >= iat->chunks.size() &&
          std::equal(iat->chunks.begin(), iat->chunks.end(), first))
        std::rotate(chunks.begin(), first, first + iat->chunks.size());
      break;
    }
    return;
  }

  const uint32_t rdata = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;

  // IAT is always placed at the beginning of .rdata section and its size
  // is aligned to 4KB. Insert it here, after all merges all done.
  if (PartialSection *importAddresses = findPartialSection(".idata$5", rdata)) {
    if (!rdataSec->chunks.empty())
      rdataSec->chunks.front()->setAlignment(
          std::max(0x1000u, rdataSec->chunks.front()->getAlignment()));
    iatSize = alignTo(iatSize, 0x1000);

    rdataSec->chunks.insert(rdataSec->chunks.begin(),
                            importAddresses->chunks.begin(),
                            importAddresses->chunks.end());
    rdataSec->contribSections.insert(rdataSec->contribSections.begin(),
                                     importAddresses);
  }

  // The auxiliary IAT is always placed at the end of the .rdata section
  // and is aligned to 4KB.
  if (PartialSection *auxIat = findPartialSection(".idata$9", rdata)) {
    auxIat->chunks.front()->setAlignment(0x1000);
    rdataSec->chunks.insert(rdataSec->chunks.end(), auxIat->chunks.begin(),
                            auxIat->chunks.end());
    rdataSec->addContributingPartialSection(auxIat);
  }

  if (!delayIdata.getAuxIat().empty()) {
    delayIdata.getAuxIat().front()->setAlignment(0x1000);
    rdataSec->chunks.insert(rdataSec->chunks.end(),
                            delayIdata.getAuxIat().begin(),
                            delayIdata.getAuxIat().end());
  }
}

// Locate the first Chunk and size of the import directory list and the
// IAT.
void Writer::locateImportTables() {
  uint32_t rdata = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;

  if (PartialSection *importDirs = findPartialSection(".idata$2", rdata)) {
    if (!importDirs->chunks.empty())
      importTableStart = importDirs->chunks.front();
    for (Chunk *c : importDirs->chunks)
      importTableSize += c->getSize();
  }

  if (PartialSection *importAddresses = findPartialSection(".idata$5", rdata)) {
    if (!importAddresses->chunks.empty())
      iatStart = importAddresses->chunks.front();
    for (Chunk *c : importAddresses->chunks)
      iatSize += c->getSize();
  }
}

// Return whether a SectionChunk's suffix (the dollar and any trailing
// suffix) should be removed and sorted into the main suffixless
// PartialSection.
static bool shouldStripSectionSuffix(SectionChunk *sc, StringRef name,
                                     bool isMinGW) {
  // On MinGW, comdat groups are formed by putting the comdat group name
  // after the '$' in the section name. For .eh_frame$<symbol>, that must
  // still be sorted before the .eh_frame trailer from crtend.o, thus just
  // strip the section name trailer. For other sections, such as
  // .tls$$<symbol> (where non-comdat .tls symbols are otherwise stored in
  // ".tls$"), they must be strictly sorted after .tls. And for the
  // hypothetical case of comdat .CRT$XCU, we definitely need to keep the
  // suffix for sorting. Thus, to play it safe, only strip the suffix for
  // the standard sections.
  if (!isMinGW)
    return false;
  if (!sc || !sc->isCOMDAT())
    return false;
  return name.starts_with(".text$") || name.starts_with(".data$") ||
         name.starts_with(".rdata$") || name.starts_with(".pdata$") ||
         name.starts_with(".xdata$") || name.starts_with(".eh_frame$");
}

void Writer::sortSections() {
  if (!ctx.config.callGraphProfile.empty()) {
    // The call graph order is per section: two leaders can have the same name.
    DenseMap<const SectionChunk *, int> order =
        computeCallGraphProfileOrder(ctx);
    for (auto it : partialSections)
      sortBySectionOrder(it.second->chunks, [&](const SectionChunk *sec) {
        return order.lookup(sec);
      });
    return;
  }
  if (!ctx.config.order.empty())
    for (auto it : partialSections)
      sortBySectionOrder(it.second->chunks, [&](const SectionChunk *sec) {
        return ctx.config.order.lookup(sec->sym->getName());
      });
}

void Writer::calculateStubDependentSizes() {
  if (ctx.config.dosStub)
    dosStubSize = alignTo(ctx.config.dosStub->getBufferSize(), 8);
  else
    dosStubSize = sizeof(dos_header) + (ctx.config.linkExeLayout()
                                            ? sizeof(dosProgramLinkExe)
                                            : sizeof(dosProgram));

  coffHeaderOffset = dosStubSize + sizeof(PEMagic);
  peHeaderOffset = coffHeaderOffset + sizeof(coff_file_header);
  dataDirOffset64 = peHeaderOffset + sizeof(pe32plus_header);
}

// Create output section objects and add them to OutputSections.
void Writer::createSections() {
  llvm::TimeTraceScope timeScope("Output sections");
  // First, create the builtin sections.
  const uint32_t data = IMAGE_SCN_CNT_INITIALIZED_DATA;
  const uint32_t bss = IMAGE_SCN_CNT_UNINITIALIZED_DATA;
  const uint32_t code = IMAGE_SCN_CNT_CODE;
  const uint32_t discardable = IMAGE_SCN_MEM_DISCARDABLE;
  const uint32_t r = IMAGE_SCN_MEM_READ;
  const uint32_t w = IMAGE_SCN_MEM_WRITE;
  const uint32_t x = IMAGE_SCN_MEM_EXECUTE;

  SmallDenseMap<std::pair<StringRef, uint32_t>, OutputSection *> sections;
  auto createSection = [&](StringRef name, uint32_t outChars) {
    OutputSection *&sec = sections[{name, outChars}];
    if (!sec) {
      sec = make<OutputSection>(name, outChars);
      ctx.outputSections.push_back(sec);
    }
    return sec;
  };

  // Try to match the section order used by link.exe.
  textSec = createSection(".text", code | r | x);
  if (isArm64EC(ctx.config.machine)) {
    wowthkSec = createSection(".wowthk", code | r | x);
    hexpthkSec = createSection(".hexpthk", code | r | x);
  }
  bssSec = createSection(".bss", bss | r | w);
  rdataSec = createSection(".rdata", data | r);
  buildidSec = createSection(".buildid", data | r);
  cvinfoSec = createSection(".cvinfo", data | r);
  if (ctx.config.machine == IMAGE_FILE_MACHINE_IA64) {
    pdataSec = createSection(".pdata", data | r);
    srdataSec = createSection(".srdata", data | r);
    sdataSec = createSection(".sdata", data | r | w);
    dataSec = createSection(".data", data | r | w);
  } else {
    dataSec = createSection(".data", data | r | w);
    pdataSec = createSection(".pdata", data | r);
  }
  idataSec = createSection(".idata", data | r);
  edataSec = createSection(".edata", data | r);
  didatSec = createSection(".didat", data | r);
  if (isArm64EC(ctx.config.machine))
    a64xrmSec = createSection(".a64xrm", data | r);
  rsrcSec = createSection(".rsrc", data | r);
  relocSec = createSection(".reloc", data | discardable | r);
  ctorsSec = createSection(".ctors", data | r | w);
  dtorsSec = createSection(".dtors", data | r | w);

  // Then bin chunks by name and output characteristics.
  for (Chunk *c : ctx.driver.getChunks()) {
    auto *sc = dyn_cast<SectionChunk>(c);
    if (sc && !sc->live) {
      if (ctx.config.verbose)
        sc->printDiscardedMessage();
      if (ctx.config.verboseREF && sc->sym && sc == sc->repl)
        Msg(ctx) << "    Discarded " << sc->sym->getName() << " from "
                 << toString(sc->file);
      // link.exe lays out groups before discarding unreferenced COMDATs, so
      // their alignment still applies to the group (even an empty one).
      if (ctx.config.linkExeLayout() && sc->isCOMDAT() && !sc->isDWARF()) {
        StringRef name = sc->getSectionName();
        if (shouldStripSectionSuffix(sc, name, ctx.config.mingw))
          name = name.split('$').first;
        PartialSection *pSec =
            createPartialSection(name, sc->getOutputCharacteristics());
        pSec->discardedAlign =
            std::max(pSec->discardedAlign, sc->getAlignment());
      }
      continue;
    }
    if (auto *cc = dyn_cast<CommonChunk>(c)) {
      if (!cc->live)
        continue;
      cc->hasData = cc->isAlphaSmallData() || cc->isIA64SmallData();
    }
    StringRef name = c->getSectionName();
    if (shouldStripSectionSuffix(sc, name, ctx.config.mingw))
      name = name.split('$').first;

    if (name.starts_with(".tls"))
      tlsAlignment = std::max(tlsAlignment, c->getAlignment());

    uint32_t chars = c->getOutputCharacteristics();
    // On x86, link.exe treats writable .CRT contributions as read-only (see
    // below), so they share groups with the read-only ones, in input order.
    if (ctx.config.linkExeLayout() && ctx.config.machine == I386 &&
        getOutputSectionName(name, false) == ".CRT" &&
        chars == (IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ |
                  IMAGE_SCN_MEM_WRITE))
      chars = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
    PartialSection *pSec = createPartialSection(name, chars);
    pSec->chunks.push_back(c);
  }

  // The same goes for the copies of COMDATs that lost to another copy.
  if (ctx.config.linkExeLayout()) {
    for (ObjFile *file : ctx.objFileInstances) {
      for (const coff_section *hdr : file->discardedComdats) {
        if (hdr->Characteristics &
            (IMAGE_SCN_LNK_INFO | IMAGE_SCN_LNK_REMOVE))
          continue;
        Expected<StringRef> name = file->getCOFFObj()->getSectionName(hdr);
        if (!name) {
          consumeError(name.takeError());
          continue;
        }
        if (name->starts_with(".debug"))
          continue;
        PartialSection *pSec = createPartialSection(
            *name, hdr->Characteristics & (permMask | typeMask));
        pSec->discardedAlign =
            std::max(pSec->discardedAlign, hdr->getAlignment());
      }
    }
  }

  // link.exe emits an empty volatile metadata directory for x86 and x64. (When
  // nothing else is in .rdata, link.exe leaves the last section out of the
  // section count, which can drop .reloc from the image; lld counts it.)
  if (ctx.config.linkExeLayout() && ctx.config.volatileMetadata &&
      (ctx.config.machine == I386 || ctx.config.machine == AMD64) &&
      !ctx.config.discardSection.contains(".rdata")) {
    PartialSection *pSec = createPartialSection(".rdata$voltmd", data | r);
    voltmdChunk = make<VolatileMetadataChunk>();
    pSec->chunks.push_back(voltmdChunk);
    ctx.forEachSymtab([&](SymbolTable &symtab) {
      Symbol *s = symtab.findUnderscore("__volatile_metadata");
      if (s && s->isUsedInRegularObj && isa<DefinedAbsolute>(s))
        replaceSymbol<DefinedSynthetic>(s, s->getName(), voltmdChunk);
    });
  }

  fixPartialSectionChars(".rsrc", data | r);
  fixPartialSectionChars(".edata", data | r);
  // Even in non MinGW cases, we might need to link against GNU import
  // libraries.
  bool hasIdata = fixGnuImportChunks();
  if (!idata.empty())
    hasIdata = true;

  if (hasIdata)
    addSyntheticIdata();

  sortSections();

  if (hasIdata)
    locateImportTables();

  for (auto thunk : ctx.symtab.sameAddressThunks)
    wowthkSec->addChunk(thunk);

  groupPad4 = needsLinkExeGroupPadding();

  // Then create an OutputSection for each section.
  // '$' and all following characters in input section names are
  // discarded when determining output section. So, .text$foo
  // contributes to .text, for example. See PE/COFF spec 3.2.
  for (auto it : partialSections) {
    PartialSection *pSec = it.second;
    StringRef name = getOutputSectionName(pSec->name, ctx.config.mingw);
    uint32_t outChars = pSec->characteristics;

    if (name == ".CRT") {
      // In link.exe, there is a special case for the I386 target where .CRT
      // sections are treated as if they have output characteristics DATA | R if
      // their characteristics are DATA | R | W. This implements the same
      // special case for all architectures, except where we follow link.exe's
      // layout (which keeps a writable .CRT writable on other targets).
      if (!ctx.config.linkExeLayout() || ctx.config.machine == I386)
        outChars = data | r;

      Log(ctx) << "Processing section " << pSec->name << " -> " << name;

      sortCRTSectionChunks(pSec->chunks);
    }

    // ARM64EC has specific placement and alignment requirements for the IAT.
    // Delay adding its chunks until appendECImportTables.
    if (isArm64EC(ctx.config.machine) &&
        (pSec->name == ".idata$5" || pSec->name == ".idata$9"))
      continue;

    // On Windows IA-64, the IAT (.idata$5) is GP-relative and lives in .sdata.
    if (ctx.config.machine == IMAGE_FILE_MACHINE_IA64 &&
        pSec->name == ".idata$5") {
      name = ".sdata";
      outChars = data | r | w;
    }

    if (ctx.config.linkExeLayout() && pSec->chunks.empty() &&
        pSec->discardedAlign > 1) {
      auto *e = make<EmptyChunk>();
      e->setAlignment(pSec->discardedAlign);
      pSec->chunks.push_back(e);
      groupPlaceholders.insert(e);
    }
    if (pSec->chunks.empty())
      continue;

    OutputSection *sec;
    if (ctx.config.linkExeLayout() && name == ".didat" &&
        !pSec->chunks.empty() && isa<SectionChunk>(pSec->chunks.front())) {
      // link.exe merges only its own delay-load tables into .rdata; input
      // .didat sections stay in a .didat section of their own.
      sec = nullptr;
      for (OutputSection *s : ctx.outputSections)
        if (s != didatSec && s->name == ".didat" &&
            s->header.Characteristics == outChars)
          sec = s;
      if (!sec) {
        sec = make<OutputSection>(".didat", outChars);
        ctx.outputSections.push_back(sec);
      }
    } else {
      sec = createSection(name, outChars);
    }
    // link.exe aligns the start of each group of same-named input sections to
    // the largest alignment in the group (and at least 4 in some ARM links).
    if (ctx.config.linkExeLayout() && !pSec->chunks.empty()) {
      uint32_t maxAlign = std::max(groupPad4 ? 4u : 1u, pSec->discardedAlign);
      for (Chunk *c : pSec->chunks)
        maxAlign = std::max(maxAlign, c->getAlignment());
      Chunk *first = pSec->chunks.front();
      if (first->getAlignment() < maxAlign)
        first->setAlignment(maxAlign);
    }
    for (Chunk *c : pSec->chunks)
      sec->addChunk(c);

    sec->addContributingPartialSection(pSec);
  }

  // Like link.exe (LNK4078), point out input sections of the same name that
  // end up in different output sections because their attributes differ.
  if (ctx.config.linkExeLayout()) {
    StringMap<OutputSection *> seen;
    for (OutputSection *sec : ctx.outputSections) {
      if (sec->chunks.empty() || sec == didatSec)
        continue;
      auto [it, inserted] = seen.try_emplace(sec->name, sec);
      if (!inserted && it->second->header.Characteristics !=
                           sec->header.Characteristics)
        Warn(ctx, 4078) << "multiple '" << sec->name
                        << "' sections found with different attributes (0x"
                        << llvm::utohexstr(sec->header.Characteristics,
                                           /*LowerCase=*/false)
                        << ")";
    }
  }

  // A section of nothing but discarded groups doesn't exist.
  for (OutputSection *sec : ctx.outputSections)
    if (!sec->chunks.empty() &&
        llvm::all_of(sec->chunks,
                     [&](Chunk *c) { return groupPlaceholders.contains(c); }))
      sec->chunks.clear();

  // link.exe merges its .edata group into .rdata right after the input
  // groups (before the linker's own groups such as $voltmd and $zzzdbg). It
  // is empty without exports, which only matters when groups are 4-aligned.
  // createExportTable puts the export tables here.
  bool exports = !ctx.symtab.exports.empty();
  if (ctx.config.linkExeLayout() && !ctx.hybridSymtab &&
      edataSec->chunks.empty() &&
      (exports || (groupPad4 && !rdataSec->chunks.empty())) &&
      llvm::any_of(ctx.config.merge,
                   [](auto &p) {
                     return p.first == ".edata" && p.second == ".rdata";
                   }) &&
      !ctx.config.merge.count(".rdata")) {
    edataPlaceholder = make<EmptyChunk>();
    edataPlaceholder->setAlignment(groupPad4 ? 4 : 1);
    auto &chunks = rdataSec->chunks;
    auto pos = chunks.end();
    while (pos != chunks.begin() && *(pos - 1) == voltmdChunk)
      --pos;
    chunks.insert(pos, edataPlaceholder);
  }

  // When import library members were loaded but none of their imports
  // survived, link.exe still lays out the (empty) .idata groups at the end of
  // .rdata, so the section ends aligned like the import lookup table.
  if (ctx.config.linkExeLayout() && !ctx.hybridSymtab && !hasIdata &&
      !idata.deadImports.empty() && !rdataSec->chunks.empty() &&
      llvm::any_of(ctx.config.merge,
                   [](auto &p) {
                     return p.first == ".idata" && p.second == ".rdata";
                   }) &&
      !ctx.config.merge.count(".rdata")) {
    Chunk *pad = make<EmptyChunk>();
    pad->setAlignment(ctx.config.wordsize);
    rdataSec->chunks.push_back(pad);
  }

  if (ctx.hybridSymtab) {
    if (OutputSection *sec = findSection(".CRT"))
      sec->splitECChunks();
  }

  // Finally, move some output sections to the end.
  sortSectionsByRank();
}

void Writer::sortSectionsByRank() {
  auto sectionOrder = [&](const OutputSection *s) {
    // Move DISCARDABLE (or non-memory-mapped) sections to the end of file
    // because the loader cannot handle holes. Runtime sections must precede
    // .reloc so their RVAs are assigned before base relocations are collected.
    // Keep strippable debug sections after .reloc to avoid leaving holes.
    if (s->header.Characteristics & IMAGE_SCN_MEM_DISCARDABLE) {
      if (s == relocSec)
        return 3;
      // Move discardable sections named .debug_ to the end, after other
      // discardable sections. Stripping only removes the sections named
      // .debug_* - thus try to avoid leaving holes after stripping.
      if (s->name.starts_with(".debug_"))
        return 4;
      return 2;
    }
    // .rsrc should come at the end of the non-discardable sections because its
    // size may change by the Win32 UpdateResources() function, causing
    // subsequent sections to move (see https://crbug.com/827082).
    if (s == rsrcSec)
      return 1;
    return 0;
  };
  llvm::stable_sort(ctx.outputSections,
                    [&](const OutputSection *s, const OutputSection *t) {
                      return sectionOrder(s) < sectionOrder(t);
                    });
}

void Writer::createMiscChunks() {
  llvm::TimeTraceScope timeScope("Misc chunks");
  Configuration *config = &ctx.config;

  for (MergeChunk *p : ctx.mergeChunkInstances) {
    if (p) {
      p->finalizeContents();
      rdataSec->addChunk(p);
    }
  }

  // Create thunks for locally-dllimported symbols.
  ctx.forEachSymtab([&](SymbolTable &symtab) {
    if (symtab.machine == IMAGE_FILE_MACHINE_POWERPC) {
      if (auto *toc = dyn_cast_or_null<DefinedSynthetic>(symtab.find(".toc"))) {
        auto *tocChunk = make<PPCTocChunk>(ctx);
        bool tocReferenced = false;
        for (ObjFile *file : ctx.objFileInstances) {
          for (Chunk *c : file->getChunks()) {
            auto *sc = dyn_cast<SectionChunk>(c);
            if (!sc || !sc->live)
              continue;
            for (const coff_relocation &rel : sc->getRelocs()) {
              uint16_t type = rel.Type & IMAGE_REL_PPC_TYPEMASK;
              if (type == IMAGE_REL_PPC_IMGLUE) {
                if (Symbol *s = file->getSymbol(rel.SymbolTableIndex))
                  ctx.ppcImglueInsts.try_emplace(s, rel.VirtualAddress);
                continue;
              }
              if (ctx.target->isMetadataRelocation(rel))
                continue;
              Symbol *s = file->getSymbol(rel.SymbolTableIndex);
              if (s == toc)
                tocReferenced = true;
              if ((type == IMAGE_REL_PPC_TOCREL16 ||
                   type == IMAGE_REL_PPC_TOCREL14) &&
                  !(rel.Type & IMAGE_REL_PPC_TOCDEFN)) {
                if (auto *def = dyn_cast_or_null<Defined>(s)) {
                  auto [it, inserted] = ctx.ppcTocOffsets.try_emplace(
                      def, tocChunk->entries.size() * sizeof(uint32_t));
                  if (inserted)
                    tocChunk->entries.push_back(def);
                }
              }
            }
          }
        }
        OutputSection *tocdSec = nullptr;
        for (OutputSection *sec : ctx.outputSections) {
          if (sec->name != ".tocd")
            continue;
          if (!tocdSec) {
            tocdSec = sec;
          } else {
            tocdSec->merge(sec);
            tocdSec->header.Characteristics |= sec->header.Characteristics;
          }
        }
        bool hasTocd = tocdSec && llvm::any_of(tocdSec->chunks, [](Chunk *c) {
                         return c->getSize() != 0;
                       });
        OutputSection *tocTargetSec = hasTocd ? tocdSec : rdataSec;
        bool targetHasData = llvm::any_of(tocTargetSec->chunks, [](Chunk *c) {
          return c->getSize() != 0;
        });
        if (tocReferenced && tocChunk->entries.empty() && !targetHasData)
          tocChunk->keepNonEmpty = true;
        ctx.ppcTocChunk = tocChunk;
        // Co-locate synthesized TOC slots with .tocd chunks when present so
        // both [toc] and [tocv] relocations stay within the signed 16-bit
        // TOC window regardless of .rdata size.
        tocTargetSec->insertChunkAtStart(tocChunk);
        // The NT PowerPC ABI uses r2 as a biased TOC anchor, allowing signed
        // 16-bit offsets to address data before and after the anchor.
        replaceSymbol<DefinedSynthetic>(toc, toc->getName(), tocChunk, 0x8000);
      }
    }

    if (symtab.machine == IMAGE_FILE_MACHINE_R4000) {
      if (auto *gp = dyn_cast_or_null<DefinedSynthetic>(symtab.find("_gp"))) {
        bool gpUsed = false;
        for (ObjFile *file : ctx.objFileInstances) {
          for (Chunk *c : file->getChunks()) {
            auto *sc = dyn_cast<SectionChunk>(c);
            if (!sc || !sc->live)
              continue;
            for (const coff_relocation &rel : sc->getRelocs()) {
              if (ctx.target->isMetadataRelocation(rel))
                continue;
              if (rel.Type == IMAGE_REL_MIPS_GPREL ||
                  rel.Type == IMAGE_REL_MIPS_LITERAL ||
                  file->getSymbol(rel.SymbolTableIndex) == gp) {
                gpUsed = true;
                break;
              }
            }
            if (gpUsed)
              break;
          }
          if (gpUsed)
            break;
        }

        OutputSection *sdataSec = nullptr;
        OutputSection *sbssSec = nullptr;
        OutputSection *gprelSec = nullptr;
        auto hasData = [](OutputSection *sec) {
          return sec && llvm::any_of(sec->chunks, [](Chunk *c) {
                   return c->getSize() != 0;
                 });
        };
        for (OutputSection *sec : ctx.outputSections) {
          if (!hasData(sec))
            continue;
          if (sec->name == ".sdata") {
            if (!sdataSec)
              sdataSec = sec;
            else {
              sdataSec->merge(sec);
              sdataSec->header.Characteristics |= sec->header.Characteristics;
            }
          } else if (sec->name == ".sbss") {
            if (!sbssSec)
              sbssSec = sec;
            else {
              sbssSec->merge(sec);
              sbssSec->header.Characteristics |= sec->header.Characteristics;
            }
          } else if ((sec->header.Characteristics & IMAGE_SCN_GPREL) &&
                     !gprelSec) {
            gprelSec = sec;
          }
        }
        // Keep .sdata and .sbss contiguous so both stay within the signed
        // 16-bit GP-relative window around _gp (.sdata + 0x8000).
        if (sdataSec && sbssSec) {
          sdataSec->merge(sbssSec);
          sbssSec = nullptr;
        }
        OutputSection *gpSec =
            sdataSec ? sdataSec : (sbssSec ? sbssSec : gprelSec);
        if (!gpSec && gpUsed)
          gpSec = hasData(dataSec) ? dataSec : rdataSec;
        if (gpSec) {
          auto *gpAnchor = make<EmptyChunk>();
          gpSec->insertChunkAtStart(gpAnchor);
          replaceSymbol<DefinedSynthetic>(gp, gp->getName(), gpAnchor, 0x8000);
        }
      }
    }

    if (!symtab.localImportChunks.empty()) {
      // On IA-64, locally dllimported __imp_ pointers are GP-relative and
      // belong in .sdata. Elsewhere, link.exe places them at the start of
      // .rdata (after the import address table).
      if (symtab.machine == IMAGE_FILE_MACHINE_IA64) {
        for (Chunk *c : symtab.localImportChunks)
          sdataSec->addChunk(c);
      } else if (config->linkExeLayout()) {
        auto &chunks = rdataSec->chunks;
        chunks.insert(chunks.begin(), symtab.localImportChunks.begin(),
                      symtab.localImportChunks.end());
      } else {
        for (Chunk *c : symtab.localImportChunks)
          rdataSec->addChunk(c);
      }
    }

    if (symtab.machine == IMAGE_FILE_MACHINE_IA64) {
      // Synthesize 8-byte .srdata pointer slots for every live
      // IMAGE_REL_IA64_LTOFF22 relocation before address assignment and GP
      // computation.
      for (ObjFile *file : ctx.objFileInstances) {
        for (Chunk *c : file->getChunks()) {
          auto *sc = dyn_cast<SectionChunk>(c);
          if (!sc || !sc->live)
            continue;
          ArrayRef<uint8_t> contents = sc->getContents();
          for (const coff_relocation &rel : sc->getRelocs()) {
            if (rel.Type != IMAGE_REL_IA64_LTOFF22)
              continue;
            auto *def = dyn_cast_or_null<Defined>(
                file->getSymbol(rel.SymbolTableIndex));
            if (!def)
              continue;
            int64_t inlineAddend = 0;
            uint32_t slot = rel.VirtualAddress & 0xFU;
            uint32_t bundleOff = rel.VirtualAddress & ~0xFU;
            if (slot <= 2U && uint64_t(bundleOff) + 16 <= contents.size()) {
              uint8_t tmpl = 0;
              uint64_t slots[3] = {0, 0, 0};
              unpackIA64Bundle(contents.data() + bundleOff, tmpl, slots[0],
                               slots[1], slots[2]);
              inlineAddend = readIA64Imm22(slots[slot]);
            }
            int64_t totalAddend =
                inlineAddend + getIA64TrailingAddend(*sc, rel);
            auto [it, inserted] =
                ctx.ia64LtoffSlots.try_emplace({def, totalAddend}, nullptr);
            if (inserted) {
              Chunk *slotChunk = make<IA64LtoffChunk>(ctx, def, totalAddend);
              it->second = slotChunk;
              srdataSec->addChunk(slotChunk);
            }
          }
        }
      }

      // Keep .sbss contiguous at the end of .sdata so all short data sections
      // stay within the signed 22-bit [-2 MiB, +2 MiB) GP window.
      for (OutputSection *sec : ctx.outputSections) {
        if (sec == srdataSec || sec == sdataSec)
          continue;
        if (sec->name == ".srdata") {
          srdataSec->merge(sec);
          srdataSec->header.Characteristics |= sec->header.Characteristics;
        } else if (sec->name == ".sdata" || sec->name == ".sbss") {
          sdataSec->merge(sec);
          sdataSec->header.Characteristics |=
              sec->header.Characteristics & ~IMAGE_SCN_CNT_UNINITIALIZED_DATA;
        }
      }

      auto hasData = [](OutputSection *sec) {
        return sec && llvm::any_of(sec->chunks, [](Chunk *c) {
                 return c->getSize() != 0;
               });
      };
      OutputSection *gpSec = nullptr;
      if (hasData(srdataSec))
        gpSec = srdataSec;
      else if (hasData(sdataSec))
        gpSec = sdataSec;
      else if (hasData(rdataSec))
        gpSec = rdataSec;
      else if (hasData(dataSec))
        gpSec = dataSec;
      else
        gpSec = textSec;

      if (auto *gp = dyn_cast_or_null<DefinedSynthetic>(symtab.find("_gp"))) {
        auto *gpAnchor = make<EmptyChunk>();
        gpAnchor->setAlignment(16);
        gpSec->insertChunkAtStart(gpAnchor);
        // Match VS 2010 link.exe: _gp = StartOf(.srdata/.sdata) + 0x200000
        // (+2 MiB), maximizing the full signed 22-bit [-2 MiB, +2 MiB) window.
        replaceSymbol<DefinedSynthetic>(gp, gp->getName(), gpAnchor, 0x200000);
        ctx.ia64GpSym = gp;
      } else if (auto *gp = dyn_cast_or_null<Defined>(symtab.find("_gp"))) {
        if (!isa<DefinedAbsolute>(gp) && gp->getChunk())
          ctx.ia64GpSym = gp;
      }
    }
  });

  // Create Debug Information Chunks
  if (config->mingw) {
    debugInfoSec = buildidSec;
  } else if (!config->mergeDebugDirectory) {
    debugInfoSec = cvinfoSec;
  } else {
    debugInfoSec = rdataSec;
  }
  // link.exe puts the debug directory at the end of the plain .rdata group and
  // the records it points to in .rdata$zzzdbg.
  bool linkExeDebugGroups =
      config->linkExeLayout() && debugInfoSec == rdataSec;
  if (config->buildIDHash != BuildIDHash::None || config->debug ||
      config->repro || config->cetCompat || config->cetCompatStrict ||
      config->cetCompatIpValidationRelaxed ||
      config->cetCompatDynamicApisInProcOnly || config->hotpatchCompat) {
    debugDirectory = make<DebugDirectoryChunk>(ctx, debugRecords);
    debugDirectory->setAlignment(4);
    if (linkExeDebugGroups)
      addRdataGroupChunks(".rdata", debugDirectory);
    else
      debugInfoSec->addChunk(debugDirectory);
  }

  if (config->debug || config->buildIDHash != BuildIDHash::None) {
    // Make a CVDebugRecordChunk even when /DEBUG:CV is not specified.  We
    // output a PDB no matter what, and this chunk provides the only means of
    // allowing a debugger to match a PDB and an executable.  So we need it even
    // if we're ultimately not going to write CodeView data to the PDB.
    buildId = make<CVDebugRecordChunk>(ctx);
    debugRecords.emplace_back(COFF::IMAGE_DEBUG_TYPE_CODEVIEW, buildId);
    ctx.forEachSymtab([&](SymbolTable &symtab) {
      if (Symbol *buildidSym = symtab.findUnderscore("__buildid"))
        replaceSymbol<DefinedSynthetic>(buildidSym, buildidSym->getName(),
                                        buildId, 4);
    });
  }

  uint16_t ex_characteristics_flags = 0;
  if (config->cetCompat)
    ex_characteristics_flags |= IMAGE_DLL_CHARACTERISTICS_EX_CET_COMPAT;
  if (config->cetCompatStrict)
    ex_characteristics_flags |=
        IMAGE_DLL_CHARACTERISTICS_EX_CET_COMPAT_STRICT_MODE;
  if (config->cetCompatIpValidationRelaxed)
    ex_characteristics_flags |=
        IMAGE_DLL_CHARACTERISTICS_EX_CET_SET_CONTEXT_IP_VALIDATION_RELAXED_MODE;
  if (config->cetCompatDynamicApisInProcOnly)
    ex_characteristics_flags |=
        IMAGE_DLL_CHARACTERISTICS_EX_CET_DYNAMIC_APIS_ALLOW_IN_PROC_ONLY;
  if (config->hotpatchCompat)
    ex_characteristics_flags |=
        IMAGE_DLL_CHARACTERISTICS_EX_HOTPATCH_COMPATIBLE;

  if (ex_characteristics_flags) {
    debugRecords.emplace_back(
        COFF::IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS,
        make<ExtendedDllCharacteristicsChunk>(ex_characteristics_flags));
  }

  if (config->repro) {
    reproRecord = make<ReproDebugRecordChunk>();
    debugRecords.emplace_back(COFF::IMAGE_DEBUG_TYPE_REPRO, reproRecord);
  }

  // Align and add each chunk referenced by the debug data directory.
  for (std::pair<COFF::DebugType, Chunk *> r : debugRecords) {
    r.second->setAlignment(4);
    if (linkExeDebugGroups)
      addRdataGroupChunks(".rdata$zzzdbg", r.second);
    else
      debugInfoSec->addChunk(r.second);
  }

  // Create SEH table. x86-only.
  if (config->safeSEH)
    createSEHTable();

  // Create /guard:cf tables if requested.
  createGuardCFTables();

  createECChunks();

  // Runtime pseudo-relocation mode also owns the start and end marker
  // symbols. Materialize an empty table when auto-import is disabled so the
  // CRT receives valid in-image addresses instead of absolute zero symbols.
  if (config->autoImport || config->pseudoRelocs)
    createRuntimePseudoRelocs();

  if (config->mingw) {
    insertCtorDtorSymbols();
    insertBssDataStartEndSymbols();
  }
}

// Create .idata section for the DLL-imported symbol table.
// The format of this section is inherently Windows-specific.
// IdataContents class abstracted away the details for us,
// so we just let it create chunks and add them to the section.
void Writer::createImportTables() {
  llvm::TimeTraceScope timeScope("Import tables");
  llvm::StringSet<> usedDelayLoads;
  // Initialize DLLOrder so that import entries are ordered in
  // the same order as in the command line. (That affects DLL
  // initialization order, and this ordering is MSVC-compatible.)
  for (ImportFile *file : ctx.importFileInstances) {
    if (!file->live) {
      if (ctx.config.linkExeLayout() && file->impSym &&
          isa<DefinedImportData>(file->impSym) &&
          !ctx.config.delayLoads.contains(StringRef(file->dllName).lower()))
        idata.deadImports.push_back(cast<DefinedImportData>(file->impSym));
      continue;
    }

    std::string dll = StringRef(file->dllName).lower();
    ctx.config.dllOrder.try_emplace(dll, ctx.config.dllOrder.size());

    if (file->impSym && !isa<DefinedImportData>(file->impSym))
      Fatal(ctx) << file->symtab.printSymbol(file->impSym) << " was replaced";
    DefinedImportData *impSym = cast_or_null<DefinedImportData>(file->impSym);
    if (ctx.config.delayLoads.contains(dll)) {
      if (!file->thunkSym)
        Fatal(ctx) << "cannot delay-load " << toString(file)
                   << " due to import of data: "
                   << file->symtab.printSymbol(impSym);
      usedDelayLoads.insert(dll);
      delayIdata.add(impSym);
    } else {
      idata.add(impSym);
    }
  }

  if (!ctx.config.delayLoadList.empty()) {
    SmallVector<StringRef, 4> unusedDelayLoads;
    for (StringRef dllName : ctx.config.delayLoadList) {
      if (!usedDelayLoads.contains(dllName.lower())) {
        Warn(ctx, 4199) << "LNK4199: /DELAYLOAD:" << dllName
                        << " ignored; no imports found from " << dllName;
        unusedDelayLoads.push_back(dllName);
      }
    }
    if (ctx.config.verboseUnusedDelayLoad && !unusedDelayLoads.empty()) {
      SmallString<256> buf;
      raw_svector_ostream os(buf);
      os << "\nUnused delay load specifications:\n";
      for (StringRef dllName : unusedDelayLoads)
        os << "  " << dllName << "\n";
      Msg(ctx) << buf;
    }
  }
}

// link.exe puts import thunks at the end of the .text$mn group.
void Writer::addImportThunk(Chunk *c) {
  if (ctx.config.linkExeLayout() && !ctx.hybridSymtab)
    addGroupChunk(textSec, ".text$mn",
                  IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ,
                  c);
  else
    textSec->addChunk(c);
}

void Writer::appendImportThunks() {
  if (ctx.importFileInstances.empty())
    return;

  llvm::TimeTraceScope timeScope("Import thunks");
  std::vector<ImportFile *> files = ctx.importFileInstances;
  if (ctx.config.linkExeLayout() && !ctx.hybridSymtab)
    sortImportsByFirstReference(ctx, files, [](ImportFile *f) { return f; });
  for (ImportFile *file : files) {
    if (!file->live)
      continue;

    if (file->thunkSym) {
      if (!isa<DefinedImportThunk>(file->thunkSym))
        Fatal(ctx) << file->symtab.printSymbol(file->thunkSym)
                   << " was replaced";
      auto *chunk = cast<DefinedImportThunk>(file->thunkSym)->getChunk();
      if (chunk->live)
        addImportThunk(chunk);
    }

    if (file->auxThunkSym) {
      if (!isa<DefinedImportThunk>(file->auxThunkSym))
        Fatal(ctx) << file->symtab.printSymbol(file->auxThunkSym)
                   << " was replaced";
      auto *chunk = cast<DefinedImportThunk>(file->auxThunkSym)->getChunk();
      if (chunk->live) {
        if (ctx.config.machine == IMAGE_FILE_MACHINE_IA64)
          rdataSec->addChunk(chunk);
        else
          textSec->addChunk(chunk);
      }
    }

    if (file->impchkThunk)
      textSec->addChunk(file->impchkThunk);
  }

  // On ARM, link.exe creates its (word-aligned) import thunk group once an
  // import library member is loaded, even if no thunk ends up in it.
  if (ctx.config.linkExeLayout() && !ctx.hybridSymtab &&
      ctx.config.machine == ARMNT &&
      llvm::any_of(files, [&](ImportFile *f) {
        return !ctx.config.delayLoads.contains(StringRef(f->dllName).lower());
      })) {
    Chunk *slot = make<EmptyChunk>();
    slot->setAlignment(4);
    addImportThunk(slot);
  }

  if (!delayIdata.empty()) {
    delayIdata.create();
    for (Chunk *c : delayIdata.getChunks())
      didatSec->addChunk(c);
    if (ctx.config.machine == IMAGE_FILE_MACHINE_IA64) {
      // On Windows IA-64, the delay-load IAT is GP-relative and lives in
      // .sdata, while module handles live in .data.
      for (Chunk *c : delayIdata.getAddresses())
        sdataSec->addChunk(c);
      for (Chunk *c : delayIdata.getModuleHandles())
        dataSec->addChunk(c);
    } else if (ctx.config.linkExeDelayLoadLayout()) {
      // link.exe puts the delay-load IAT before the module handles, or with
      // /guard:cf in its own writable .didat section.
      if (ctx.config.guardCF != GuardCFLevel::Off) {
        delayIatSec = make<OutputSection>(
            ".didat", IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ |
                          IMAGE_SCN_MEM_WRITE);
        ctx.outputSections.push_back(delayIatSec);
      }
      for (Chunk *c : delayIdata.getAddresses())
        (delayIatSec ? delayIatSec : dataSec)->addChunk(c);
      for (Chunk *c : delayIdata.getModuleHandles())
        dataSec->addChunk(c);
    } else {
      for (Chunk *c : delayIdata.getDataChunks())
        dataSec->addChunk(c);
    }
    for (Chunk *c : delayIdata.getCodeChunks())
      addImportThunk(c);
    for (Chunk *c : delayIdata.getCodePData())
      pdataSec->addChunk(c);
    for (Chunk *c : delayIdata.getAuxIatCopy())
      rdataSec->addChunk(c);
    for (Chunk *c : delayIdata.getCodeUnwindInfo())
      rdataSec->addChunk(c);
  }
}

void Writer::createExportTable() {
  llvm::TimeTraceScope timeScope("Export table");
  if (!edataSec->chunks.empty()) {
    // Allow using a custom built export table from input object files, instead
    // of having the linker synthesize the tables.
    if (!ctx.hybridSymtab) {
      ctx.symtab.edataStart = edataSec->chunks.front();
      ctx.symtab.edataEnd = edataSec->chunks.back();
    } else {
      // On hybrid target, split EC and native chunks.
      llvm::stable_sort(edataSec->chunks, [=](const Chunk *a, const Chunk *b) {
        return (a->getMachine() != ARM64) < (b->getMachine() != ARM64);
      });

      for (auto chunk : edataSec->chunks) {
        if (chunk->getMachine() != ARM64) {
          ctx.symtab.edataStart = chunk;
          ctx.symtab.edataEnd = edataSec->chunks.back();
          break;
        }

        if (!ctx.hybridSymtab->edataStart)
          ctx.hybridSymtab->edataStart = chunk;
        ctx.hybridSymtab->edataEnd = chunk;
      }
    }
  }
  ctx.forEachActiveSymtab([&](SymbolTable &symtab) {
    if (symtab.edataStart) {
      if (symtab.hadExplicitExports)
        Warn(ctx) << "literal .edata sections override exports";
    } else if (!symtab.exports.empty()) {
      std::vector<Chunk *> edataChunks;
      createEdataChunks(symtab, edataChunks);
      // link.exe starts the export directory on a 16-byte boundary.
      if (ctx.config.linkExeLayout()) {
        edataChunks.front()->setAlignment(16);
        syntheticEdata = true;
      }
      if (edataPlaceholder) {
        auto &chunks = rdataSec->chunks;
        chunks.insert(llvm::find(chunks, edataPlaceholder) + 1,
                      edataChunks.begin(), edataChunks.end());
      } else {
        for (Chunk *c : edataChunks)
          edataSec->addChunk(c);
      }
      symtab.edataStart = edataChunks.front();
      symtab.edataEnd = edataChunks.back();
    }

    // Warn on exported deleting destructor.
    for (auto e : symtab.exports)
      if (e.sym && e.sym->getName().starts_with("??_G"))
        Warn(ctx) << "export of deleting dtor: " << toString(ctx, *e.sym);
  });
}

void Writer::removeUnusedSections() {
  llvm::TimeTraceScope timeScope("Remove unused sections");
  // Remove sections that we can be sure won't get content, to avoid
  // allocating space for their section headers.
  auto isUnused = [this](OutputSection *s) {
    if (s == relocSec)
      return false; // This section is populated later.
    return llvm::all_of(s->chunks, [](Chunk *c) {
      return isa<SectionChunk>(c) && c->getSize() == 0 && !c->getEntryThunk();
    });
  };
  llvm::erase_if(ctx.outputSections, isUnused);
}

void Writer::layoutSections() {
  llvm::TimeTraceScope timeScope("Layout sections");
  if (ctx.config.sectionOrder.empty())
    return;

  llvm::stable_sort(ctx.outputSections,
                    [this](const OutputSection *a, const OutputSection *b) {
                      auto itA = ctx.config.sectionOrder.find(a->name.str());
                      auto itB = ctx.config.sectionOrder.find(b->name.str());
                      bool aInOrder = itA != ctx.config.sectionOrder.end();
                      bool bInOrder = itB != ctx.config.sectionOrder.end();

                      // Put unspecified sections after all specified sections
                      if (aInOrder && bInOrder) {
                        return itA->second < itB->second;
                      } else if (aInOrder && !bInOrder) {
                        return true; // ordered sections come before unordered
                      } else {
                        // (!aInOrder && bInOrder): unordered comes after
                        // ordered
                        // (!aInOrder && !bInOrder): both unspecified, preserve
                        // the original order
                        return false;
                      }
                    });
}

// The Windows loader doesn't seem to like empty sections,
// so we remove them if any.
void Writer::removeEmptySections() {
  llvm::TimeTraceScope timeScope("Remove empty sections");
  auto isEmpty = [](OutputSection *s) { return s->getVirtualSize() == 0; };
  llvm::erase_if(ctx.outputSections, isEmpty);
}

void Writer::assignOutputSectionIndices() {
  llvm::TimeTraceScope timeScope("Output sections indices");
  // Assign final output section indices, and assign each chunk to its output
  // section.
  uint32_t idx = 1;
  for (OutputSection *os : ctx.outputSections) {
    os->sectionIndex = idx;
    for (Chunk *c : os->chunks)
      c->setOutputSectionIdx(idx);
    ++idx;
  }

  // The merged TLS template keeps its own base for section-relative
  // relocations, within the section it was merged into.
  if (OutputSection *tls = ctx.tlsTemplateSection) {
    OutputSection *host = ctx.getOutputSection(ctx.tlsTemplateStart);
    tls->header.VirtualAddress = ctx.tlsTemplateStart->getRVA();
    tls->sectionIndex = host ? host->sectionIndex : 0;
  }

  // Merge chunks are containers of chunks, so assign those an output section
  // too.
  for (MergeChunk *mc : ctx.mergeChunkInstances)
    if (mc)
      for (SectionChunk *sc : mc->sections)
        if (sc && sc->live)
          sc->setOutputSectionIdx(mc->getOutputSectionIdx());
}

std::optional<coff_symbol16> Writer::createSymbol(Defined *def) {
  coff_symbol16 sym;
  switch (def->kind()) {
  case Symbol::DefinedAbsoluteKind: {
    auto *da = dyn_cast<DefinedAbsolute>(def);
    // Note: COFF symbol can only store 32-bit values, so 64-bit absolute
    // values will be truncated.
    sym.Value = da->getVA();
    sym.SectionNumber = IMAGE_SYM_ABSOLUTE;
    break;
  }
  default: {
    // Don't write symbols that won't be written to the output to the symbol
    // table.
    // We also try to write DefinedSynthetic as a normal symbol. Some of these
    // symbols do point to an actual chunk, like __safe_se_handler_table. Others
    // like __ImageBase are outside of sections and thus cannot be represented.
    Chunk *c = def->getChunk();
    if (!c)
      return std::nullopt;
    OutputSection *os = ctx.getOutputSection(c);
    if (!os)
      return std::nullopt;

    sym.Value = def->getRVA() - os->getRVA();
    sym.SectionNumber = os->sectionIndex;
    break;
  }
  }

  // Symbols that are runtime pseudo relocations don't point to the actual
  // symbol data itself (as they are imported), but points to the IAT entry
  // instead. Avoid emitting them to the symbol table, as they can confuse
  // debuggers.
  if (def->isRuntimePseudoReloc)
    return std::nullopt;

  StringRef name = def->getName();
  if (name.size() > COFF::NameSize) {
    sym.Name.Offset.Zeroes = 0;
    sym.Name.Offset.Offset = 0; // Filled in later.
    strtab.add(name);
  } else {
    memset(sym.Name.ShortName, 0, COFF::NameSize);
    memcpy(sym.Name.ShortName, name.data(), name.size());
  }

  if (auto *d = dyn_cast<DefinedCOFF>(def)) {
    COFFSymbolRef ref = d->getCOFFSymbol();
    sym.Type = ref.getType();
    sym.StorageClass = ref.getStorageClass();
  } else if (def->kind() == Symbol::DefinedImportThunkKind) {
    sym.Type = (IMAGE_SYM_DTYPE_FUNCTION << SCT_COMPLEX_TYPE_SHIFT) |
               IMAGE_SYM_TYPE_NULL;
    sym.StorageClass = IMAGE_SYM_CLASS_EXTERNAL;
  } else {
    sym.Type = IMAGE_SYM_TYPE_NULL;
    sym.StorageClass = IMAGE_SYM_CLASS_EXTERNAL;
  }
  sym.NumberOfAuxSymbols = 0;
  return sym;
}

void Writer::createSymbolAndStringTable() {
  llvm::TimeTraceScope timeScope("Symbol and string table");
  // PE/COFF images are limited to 8 byte section names. Longer names can be
  // supported by writing a non-standard string table, but this string table is
  // not mapped at runtime and the long names will therefore be inaccessible.
  // link.exe always truncates section names to 8 bytes, whereas binutils always
  // preserves long section names via the string table. LLD adopts a hybrid
  // solution where discardable sections have long names preserved and
  // non-discardable sections have their names truncated, to ensure that any
  // section which is mapped at runtime also has its name mapped at runtime.

  // LLVM offloading sections are an exception: sections prefixed with ".llvm."
  // or "llvm_" contain LLVM-specific metadata and bitcode that are only
  // consumed by LLVM tools and libraries. These consumers resolve a loaded
  // DLL handle to its corresponding file on disk and use LLVM's COFF reader to
  // locate and read the sections by their full names. Since these sections are
  // never consumed directly from the mapped image or by standard Windows
  // tooling, their full names are preserved in the string table.
  SmallVector<OutputSection *> longNameSections;
  for (OutputSection *sec : ctx.outputSections) {
    if (sec->name.size() <= COFF::NameSize)
      continue;
    if ((sec->header.Characteristics & IMAGE_SCN_MEM_DISCARDABLE) == 0 &&
        !((sec->name).starts_with(".llvm.") ||
          (sec->name).starts_with("llvm_")))
      continue;
    if (ctx.config.warnLongSectionNames) {
      Warn(ctx)
          << "section name " << sec->name
          << " is longer than 8 characters and will use a non-standard string "
             "table";
    }
    // Put the section name in the begin of strtab so that its offset is less
    // than Max7DecimalOffset otherwise lldb/gdb will not read it.
    strtab.add(sec->name, /*Priority=*/UINT8_MAX);
    longNameSections.push_back(sec);
  }

  std::vector<std::pair<size_t, StringRef>> longNameSymbols;
  if (ctx.config.writeSymtab) {
    for (ObjFile *file : ctx.objFileInstances) {
      for (Symbol *b : file->getSymbols()) {
        auto *d = dyn_cast_or_null<Defined>(b);
        if (!d || d->writtenToSymtab)
          continue;
        d->writtenToSymtab = true;
        if (auto *dc = dyn_cast_or_null<DefinedCOFF>(d)) {
          COFFSymbolRef symRef = dc->getCOFFSymbol();
          if (symRef.isSectionDefinition() ||
              symRef.getStorageClass() == COFF::IMAGE_SYM_CLASS_LABEL)
            continue;
        }

        if (std::optional<coff_symbol16> sym = createSymbol(d)) {
          if (d->getName().size() > COFF::NameSize)
            longNameSymbols.emplace_back(outputSymtab.size(), d->getName());
          outputSymtab.push_back(*sym);
        }

        if (auto *dthunk = dyn_cast<DefinedImportThunk>(d)) {
          if (!dthunk->wrappedSym->writtenToSymtab) {
            dthunk->wrappedSym->writtenToSymtab = true;
            if (std::optional<coff_symbol16> sym =
                    createSymbol(dthunk->wrappedSym)) {
              if (dthunk->wrappedSym->getName().size() > COFF::NameSize)
                longNameSymbols.emplace_back(outputSymtab.size(),
                                             dthunk->wrappedSym->getName());
              outputSymtab.push_back(*sym);
            }
          }
        }
      }
    }
  }

  if (outputSymtab.empty() && strtab.empty())
    return;

  strtab.finalize();
  for (OutputSection *sec : longNameSections)
    sec->setStringTableOff(strtab.getOffset(sec->name));
  for (auto P : longNameSymbols) {
    coff_symbol16 &sym = outputSymtab[P.first];
    sym.Name.Offset.Offset = strtab.getOffset(P.second);
  }

  // We position the symbol table to be adjacent to the end of the last section.
  uint64_t fileOff = fileSize;
  pointerToSymbolTable = fileOff;
  fileOff += outputSymtab.size() * sizeof(coff_symbol16);
  fileOff += strtab.getSize();
  fileSize = alignTo(fileOff, ctx.config.fileAlign);
}

StringRef Writer::getMergeDestination(StringRef fromSection,
                                      StringRef toSection) {
  StringSet<> names;
  while (true) {
    if (!names.insert(toSection).second)
      Fatal(ctx) << "/merge: cycle found for section '" << fromSection << "'";
    auto i = ctx.config.merge.find(toSection);
    if (i == ctx.config.merge.end())
      break;
    toSection = i->second;
  }
  return toSection;
}

void Writer::mergeSection(const std::map<StringRef, StringRef>::value_type &p) {
  if (p.first == p.second)
    return;

  StringRef toSection = getMergeDestination(p.first, p.second);

  OutputSection *from = findSection(p.first);
  // Of several sections by that name (with different attributes), link.exe
  // merges the one the input contributes to first.
  if (ctx.config.linkExeLayout() && from && p.first != ".didat") {
    if (inputOrder.empty())
      for (Chunk *c : ctx.driver.getChunks())
        inputOrder.try_emplace(c, inputOrder.size());
    auto firstInput = [&](OutputSection *s) {
      size_t first = SIZE_MAX;
      for (Chunk *c : s->chunks) {
        auto it = inputOrder.find(c);
        if (it != inputOrder.end())
          first = std::min(first, it->second);
      }
      return first;
    };
    size_t best = firstInput(from);
    for (OutputSection *s : ctx.outputSections) {
      if (s == from || s->name != p.first)
        continue;
      size_t f = firstInput(s);
      if (f < best) {
        best = f;
        from = s;
      }
    }
  }
  OutputSection *to = findSection(toSection);
  if (!from)
    return;
  // Preserve TLS template alignment and template-relative SECREL base whenever
  // .tls is merged into another section (implicitly into .rdata in link.exe
  // layout, or via an explicit /merge:.tls=<dest>).
  if (p.first == ".tls") {
    // link.exe's implicit .tls=.rdata merge moves only a writable .tls.
    if (!ctx.config.userMerges.contains(".tls") &&
        !(from->header.Characteristics & IMAGE_SCN_MEM_WRITE))
      return;
    if (to && !from->chunks.empty()) {
      // Align the start of the merged TLS template to the maximum alignment of
      // its chunks so template-relative (SECREL) offsets preserve every TLS
      // variable's alignment after the loader copies the template into an
      // aligned runtime block.
      uint32_t maxAlign = 1;
      for (Chunk *c : from->chunks)
        maxAlign = std::max(maxAlign, c->getAlignment());
      if (from->chunks.front()->getAlignment() < maxAlign)
        from->chunks.front()->setAlignment(maxAlign);
      ctx.mergedTlsChunks.insert(from->chunks.begin(), from->chunks.end());
      ctx.tlsTemplateStart = from->chunks.front();
      ctx.tlsTemplateSection =
          make<OutputSection>(".tls", from->header.Characteristics);
    }
  }
  if (!to) {
    from->name = toSection;
    return;
  }
  to->merge(from);

  // link.exe orders the contributions of a merged section by section name, as
  // if they had the same name before the '$'. Only reorder sections that hold
  // nothing but input sections. Merged .bss stays at the end, as in link.exe,
  // so that its zeros take no space in the file.
  if (!ctx.config.linkExeLayout())
    return;
  // The import and export tables and the zeros of .bss keep their own places;
  // the other sections link.exe merges itself (.xdata, .00cfg) are sorted in
  // by name like the rest.
  if (llvm::is_contained({".bss", ".idata", ".didat", ".edata", ".tls"},
                         p.first))
    return;
  // Chunks outside any group keep their place if they lead the section (like
  // locally imported pointers) and otherwise follow the merged groups (like
  // the .edata group link.exe merges in afterwards).
  DenseSet<Chunk *> grouped;
  for (PartialSection *ps : to->contribSections)
    grouped.insert(ps->chunks.begin(), ps->chunks.end());
  size_t present = llvm::count_if(
      to->chunks, [&](Chunk *c) { return grouped.contains(c); });
  if (present != grouped.size())
    return;
  std::vector<Chunk *> leading, trailing;
  bool seenGroup = false;
  for (Chunk *c : to->chunks) {
    if (grouped.contains(c))
      seenGroup = true;
    else
      (seenGroup ? trailing : leading).push_back(c);
  }
  // The import, delay import and export tables, which link.exe merges in last,
  // follow the sorted groups in their own order.
  auto key = [](const PartialSection *p) {
    StringRef n = p->name;
    bool tables = n.starts_with(".idata") || n.starts_with(".didat") ||
                  n.starts_with(".edata");
    return std::make_pair(tables, tables ? StringRef() : n);
  };
  llvm::stable_sort(to->contribSections,
                    [&](const PartialSection *a, const PartialSection *b) {
                      return key(a) < key(b);
                    });
  to->chunks = std::move(leading);
  for (PartialSection *ps : to->contribSections)
    to->chunks.insert(to->chunks.end(), ps->chunks.begin(), ps->chunks.end());
  to->chunks.insert(to->chunks.end(), trailing.begin(), trailing.end());
}

// Order the sections as link.exe does: code, then uninitialized data, then
// initialized data, each in the order the input first contributes to them
// under the section's own name, except that .rdata and .data lead the
// initialized data. Contributions merged in from other names (/merge) do not
// move a section; a section made only of merged contributions follows the
// others, in the order of those contributions. A section is code if any
// contribution is code, otherwise uninitialized data if all contributions
// are. Sections without input contributions come last.
void Writer::sortSectionsLikeLinkExe() {
  if (!ctx.config.linkExeLayout())
    return;
  DenseMap<Chunk *, size_t> inputOrder;
  for (Chunk *c : ctx.driver.getChunks())
    inputOrder.try_emplace(c, inputOrder.size());
  using Key = std::tuple<int, int, size_t, size_t>;
  DenseMap<OutputSection *, Key> keys;
  for (OutputSection *sec : ctx.outputSections) {
    size_t own = SIZE_MAX, first = SIZE_MAX;
    bool anyCode = false, allBss = true;
    for (Chunk *c : sec->chunks) {
      auto it = inputOrder.find(c);
      if (it == inputOrder.end())
        continue;
      first = std::min(first, it->second);
      if (it->second < own &&
          getOutputSectionName(c->getSectionName(), ctx.config.mingw) ==
              sec->name)
        own = it->second;
      uint32_t ch = c->getOutputCharacteristics();
      anyCode |= (ch & IMAGE_SCN_CNT_CODE) != 0;
      allBss &= (ch & IMAGE_SCN_CNT_UNINITIALIZED_DATA) &&
                !(ch & (IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_CNT_CODE));
    }
    if (first == SIZE_MAX) {
      uint32_t ch = sec->header.Characteristics;
      anyCode = ch & IMAGE_SCN_CNT_CODE;
      allBss = (ch & IMAGE_SCN_CNT_UNINITIALIZED_DATA) &&
               !(ch & IMAGE_SCN_CNT_INITIALIZED_DATA);
    }
    int category = anyCode ? 0 : allBss ? 1 : 2;
    int lead = 4;
    if (sec == rdataSec)
      lead = 0;
    else if (sec == dataSec)
      lead = 1;
    else if (sec == idataSec)
      lead = 2;
    else if (sec->name == ".didat" && sec != delayIatSec &&
             (sec->header.Characteristics & IMAGE_SCN_MEM_WRITE))
      lead = 3;
    // .rdata and .data are initialized data even if they hold merged .bss.
    if (lead != 4)
      category = 2;
    keys[sec] = Key(category, category == 2 ? lead : 4, own, first);
  }
  llvm::stable_sort(ctx.outputSections, [&](OutputSection *a, OutputSection *b) {
    return keys[a] < keys[b];
  });
  sortSectionsByRank();
}

void Writer::mergeSections() {
  llvm::TimeTraceScope timeScope("Merge sections");
  if (!pdataSec->chunks.empty()) {
    if (isArm64EC(ctx.config.machine)) {
      // On ARM64EC .pdata may contain both ARM64 and X64 data. Split them by
      // sorting and store their regions separately.
      llvm::stable_sort(pdataSec->chunks, [=](const Chunk *a, const Chunk *b) {
        return (a->getMachine() == AMD64) < (b->getMachine() == AMD64);
      });

      for (auto chunk : pdataSec->chunks) {
        if (chunk->getMachine() == AMD64) {
          hybridPdata.first = chunk;
          hybridPdata.last = pdataSec->chunks.back();
          break;
        }

        if (!pdata.first)
          pdata.first = chunk;
        pdata.last = chunk;
      }
    } else {
      pdata.first = pdataSec->chunks.front();
      pdata.last = pdataSec->chunks.back();
    }
  }

  // link.exe applies the /merge options before its own default merges.
  for (int pass = 0; pass < 2; ++pass) {
    for (auto &p : ctx.config.merge) {
      if (p.first == ".bss")
        continue;
      bool user = ctx.config.userMerges.contains(p.first);
      if (ctx.config.linkExeLayout() ? user != (pass == 0) : pass == 1)
        continue;
      // When .rdata itself is merged elsewhere, link.exe keeps the import
      // tables in their own .idata section.
      if (ctx.config.linkExeLayout() && p.first == ".idata" &&
          p.second == ".rdata") {
        auto it = ctx.config.merge.find(".rdata");
        if (it != ctx.config.merge.end() && it->second != ".rdata")
          continue;
      }
      mergeSection(p);
    }
  }

  // Because .bss contains all zeros, it should be merged at the end of
  // whatever section it is being merged into (usually .data) so that the image
  // need not actually contain all of the zeros.
  auto it = ctx.config.merge.find(".bss");
  if (it != ctx.config.merge.end()) {
    // Resolve the final merge target name following the chain.
    StringRef toSection = getMergeDestination(it->first, it->second);
    // Don't merge .bss into a shared section. MSVC link.exe keeps .bss
    // separate when the target has IMAGE_SCN_MEM_SHARED, preventing unexpected
    // sharing across processes.
    OutputSection *target = findSection(toSection);
    uint32_t permissions =
        target ? target->getPermissions() : bssSec->getPermissions();
    if (auto defSecIt = ctx.config.defSection.find(toSection);
        defSecIt != ctx.config.defSection.end())
      permissions = defSecIt->second.apply(permissions);
    auto secIt = ctx.config.section.find(toSection);
    if (secIt != ctx.config.section.end())
      permissions = secIt->second.apply(permissions);
    if (!(permissions & IMAGE_SCN_MEM_SHARED))
      mergeSection({it->first, toSection});
  }
}

// EC targets may have chunks of various architectures mixed together at this
// point. Group code chunks of the same architecture together by sorting chunks
// by their EC range type.
void Writer::sortECChunks() {
  if (!isArm64EC(ctx.config.machine))
    return;

  for (OutputSection *sec : ctx.outputSections) {
    if (sec->isCodeSection())
      llvm::stable_sort(sec->chunks, [=](const Chunk *a, const Chunk *b) {
        std::optional<chpe_range_type> aType = a->getArm64ECRangeType(),
                                       bType = b->getArm64ECRangeType();
        return bType && (!aType || *aType < *bType);
      });
  }
}

uint32_t Writer::getChunkFunctionPadding(const OutputSection *sec,
                                         const Chunk *c) const {
  if (!sec->isCodeSection() || c->getSize() == 0)
    return 0;
  uint32_t pad = ctx.config.functionPadMin;
  if (ctx.config.exportPadMin && exportedCodeChunks.contains(c))
    pad = std::max(pad, ctx.config.exportPadMin);
  if (!pad)
    return 0;
  // On x86, link.exe only pads chunks compiled with /hotpatch (or import
  // thunks). On x64, ARMNT, and ARM64, link.exe pads all code SectionChunks and
  // ImportThunkChunks unconditionally when requested.
  if (c->getMachine() == AMD64 || c->getMachine() == ARMNT ||
      isAnyArm64(c->getMachine()))
    return (isa<SectionChunk>(c) || isa<ImportThunkChunk>(c)) ? pad : 0;
  return c->isHotPatchable() ? pad : 0;
}

// Visits all sections to assign incremental, non-overlapping RVAs and
// file offsets.
void Writer::assignAddresses() {
  llvm::TimeTraceScope timeScope("Assign addresses");
  Configuration *config = &ctx.config;

  // We need to create EC code map so that ECCodeMapChunk knows its size.
  // We do it here to make sure that we account for range extension chunks.
  createECCodeMap();

  sizeOfHeaders = dosStubSize + sizeof(PEMagic) + sizeof(coff_file_header) +
                  sizeof(data_directory) * numberOfDataDirectory +
                  sizeof(coff_section) * ctx.outputSections.size();
  sizeOfHeaders +=
      config->is64() ? sizeof(pe32plus_header) : sizeof(pe32_header);
  sizeOfHeaders = alignTo(sizeOfHeaders, config->fileAlign);
  fileSize = sizeOfHeaders;

  // The first page is kept unmapped.
  uint64_t rva = alignTo(sizeOfHeaders, config->align);

  for (OutputSection *sec : ctx.outputSections) {
    llvm::TimeTraceScope timeScope("Section: ", sec->name);
    if (auto it = config->section.find(sec->name);
        it != config->section.end() && it->second.align)
      rva = alignTo(rva, it->second.align);
    if (sec == relocSec) {
      sec->chunks.clear();
      addBaserels();
      if (ctx.dynamicRelocs) {
        ctx.dynamicRelocs->finalize();
        relocSec->addChunk(ctx.dynamicRelocs);
      }
    }
    uint64_t rawSize = 0, virtualSize = 0;
    sec->header.VirtualAddress = rva;

    std::optional<chpe_range_type> prevECRange;

    for (Chunk *c : sec->chunks) {
      // Alignment EC code range baudaries.
      if (isArm64EC(ctx.config.machine) && sec->isCodeSection()) {
        std::optional<chpe_range_type> rangeType = c->getArm64ECRangeType();
        if (rangeType != prevECRange) {
          virtualSize = alignTo(virtualSize, 4096);
          prevECRange = rangeType;
        }
      }
      if (uint32_t padding = getChunkFunctionPadding(sec, c))
        virtualSize += padding;
      // If chunk has EC entry thunk, reserve a space for an offset to the
      // thunk.
      if (c->getEntryThunk())
        virtualSize += sizeof(uint32_t);
      virtualSize = alignTo(virtualSize, c->getAlignment());
      c->setRVA(rva + virtualSize);
      virtualSize += c->getSize();
      if (c->hasData)
        rawSize = alignTo(virtualSize, config->fileAlign);
    }
    if (virtualSize > UINT32_MAX)
      Err(ctx) << "section larger than 4 GiB: " << sec->name;
    sec->header.VirtualSize = virtualSize;
    sec->header.SizeOfRawData = rawSize;
    if (rawSize != 0)
      sec->header.PointerToRawData = fileSize;
    rva += alignTo(virtualSize, config->align);
    fileSize += alignTo(rawSize, config->fileAlign);
  }
  sizeOfImage = alignTo(rva, config->align);
  // A 32-bit image must end below 2GB, or 4GB if large address aware
  // (link.exe: LNK1249).
  if (!config->is64() && config->linkExeLayout() && !reportedExtent &&
      config->imageBase + sizeOfImage >=
          (config->largeAddressAware ? 0x100000000ull : 0x80000000ull))
  {
    reportedExtent = true;
    Err(ctx) << "image exceeds maximum extent with base address 0x"
             << Twine::utohexstr(config->imageBase) << " and size 0x"
             << Twine::utohexstr(sizeOfImage);
  }

  // Assign addresses to sections in MergeChunks.
  for (MergeChunk *mc : ctx.mergeChunkInstances)
    if (mc)
      mc->assignSubsectionRVAs();
}

template <typename PEHeaderTy> void Writer::writeHeader() {
  // Write DOS header. For backwards compatibility, the first part of a PE/COFF
  // executable consists of an MS-DOS MZ executable. If the executable is run
  // under DOS, that program gets run (usually to just print an error message).
  // When run under Windows, the loader looks at AddressOfNewExeHeader and uses
  // the PE header instead.
  Configuration *config = &ctx.config;

  uint8_t *buf = buffer->getBufferStart();
  auto *dos = reinterpret_cast<dos_header *>(buf);

  // Write DOS program.
  if (config->dosStub) {
    memcpy(buf, config->dosStub->getBufferStart(),
           config->dosStub->getBufferSize());
    // MS link.exe accepts an invalid `e_lfanew` (AddressOfNewExeHeader) and
    // updates it automatically. Replicate the same behaviour.
    dos->AddressOfNewExeHeader = alignTo(config->dosStub->getBufferSize(), 8);
    // Unlike MS link.exe, LLD accepts non-8-byte-aligned stubs.
    // In that case, we add zero paddings ourselves.
    buf += alignTo(config->dosStub->getBufferSize(), 8);
  } else {
    buf += sizeof(dos_header);
    dos->Magic[0] = 'M';
    dos->Magic[1] = 'Z';
    dos->UsedBytesInTheLastPage = dosStubSize % 512;
    dos->FileSizeInPages = divideCeil(dosStubSize, 512);
    dos->HeaderSizeInParagraphs = sizeof(dos_header) / 16;

    dos->AddressOfRelocationTable = sizeof(dos_header);
    dos->AddressOfNewExeHeader = dosStubSize;

    if (config->linkExeLayout()) {
      // The header values link.exe writes.
      dos->UsedBytesInTheLastPage = 0x90;
      dos->FileSizeInPages = 3;
      dos->MaximumExtraParagraphs = 0xffff;
      dos->InitialSP = 0xb8;
      memcpy(buf, dosProgramLinkExe, sizeof(dosProgramLinkExe));
      buf += sizeof(dosProgramLinkExe);
    } else {
      memcpy(buf, dosProgram, sizeof(dosProgram));
      buf += sizeof(dosProgram);
    }
  }

  // Make sure DOS stub is aligned to 8 bytes at this point
  assert((buf - buffer->getBufferStart()) % 8 == 0);

  // Write PE magic
  memcpy(buf, PEMagic, sizeof(PEMagic));
  buf += sizeof(PEMagic);

  // Write COFF header
  assert(coffHeaderOffset ==
         static_cast<size_t>(buf - buffer->getBufferStart()));
  auto *coff = reinterpret_cast<coff_file_header *>(buf);
  buf += sizeof(*coff);
  SymbolTable &symtab =
      ctx.config.machine == ARM64X ? *ctx.hybridSymtab : ctx.symtab;
  coff->Machine = symtab.isEC() ? AMD64 : symtab.machine;
  coff->NumberOfSections = ctx.outputSections.size();
  coff->Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE;
  if (config->largeAddressAware)
    coff->Characteristics |= IMAGE_FILE_LARGE_ADDRESS_AWARE;
  if (!config->is64())
    coff->Characteristics |= IMAGE_FILE_32BIT_MACHINE;
  bool isEFI = config->subsystem == IMAGE_SUBSYSTEM_EFI_APPLICATION ||
               config->subsystem == IMAGE_SUBSYSTEM_EFI_BOOT_SERVICE_DRIVER ||
               config->subsystem == IMAGE_SUBSYSTEM_EFI_RUNTIME_DRIVER ||
               config->subsystem == IMAGE_SUBSYSTEM_EFI_ROM;
  if (config->dll || (!config->mingw && isEFI))
    coff->Characteristics |= IMAGE_FILE_DLL;
  if (config->driverUponly)
    coff->Characteristics |= IMAGE_FILE_UP_SYSTEM_ONLY;
  if (!config->relocatable)
    coff->Characteristics |= IMAGE_FILE_RELOCS_STRIPPED;
  if (config->swaprunCD)
    coff->Characteristics |= IMAGE_FILE_REMOVABLE_RUN_FROM_SWAP;
  if (config->swaprunNet)
    coff->Characteristics |= IMAGE_FILE_NET_RUN_FROM_SWAP;
  coff->SizeOfOptionalHeader =
      sizeof(PEHeaderTy) + sizeof(data_directory) * numberOfDataDirectory;

  // Write PE header
  assert(peHeaderOffset == static_cast<size_t>(buf - buffer->getBufferStart()));
  auto *pe = reinterpret_cast<PEHeaderTy *>(buf);
  buf += sizeof(*pe);
  pe->Magic = config->is64() ? PE32Header::PE32_PLUS : PE32Header::PE32;

  // If {Major,Minor}LinkerVersion is left at 0.0, then for some
  // reason signing the resulting PE file with Authenticode produces a
  // signature that fails to validate on Windows 7 (but is OK on 10).
  // Set it to 14.0, which is what VS2015 outputs, and which avoids
  // that problem.
  pe->MajorLinkerVersion = 14;
  pe->MinorLinkerVersion = 0;

  pe->ImageBase = config->imageBase;
  pe->SectionAlignment = config->align;
  pe->FileAlignment = config->fileAlign;
  pe->MajorImageVersion = config->majorImageVersion;
  pe->MinorImageVersion = config->minorImageVersion;
  pe->MajorOperatingSystemVersion = config->majorOSVersion;
  pe->MinorOperatingSystemVersion = config->minorOSVersion;
  pe->MajorSubsystemVersion = config->majorSubsystemVersion;
  pe->MinorSubsystemVersion = config->minorSubsystemVersion;
  pe->Subsystem = config->subsystem;
  pe->SizeOfImage = sizeOfImage;
  pe->SizeOfHeaders = sizeOfHeaders;
  if (!config->noEntry) {
    Defined *entry = cast<Defined>(symtab.entry);
    // An entry point in Thumb code must have the LSB set.
    pe->AddressOfEntryPoint = config->machine == ARMNT
                                  ? getARMTargetRVA(entry)
                                  : entry->getRVA();
  }
  pe->SizeOfStackReserve = config->stackReserve;
  pe->SizeOfStackCommit = config->stackCommit;
  pe->SizeOfHeapReserve = config->heapReserve;
  pe->SizeOfHeapCommit = config->heapCommit;
  if (config->appContainer)
    pe->DLLCharacteristics |= IMAGE_DLL_CHARACTERISTICS_APPCONTAINER;
  if (config->driverWdm)
    pe->DLLCharacteristics |= IMAGE_DLL_CHARACTERISTICS_WDM_DRIVER;
  if (config->dynamicBase)
    pe->DLLCharacteristics |= IMAGE_DLL_CHARACTERISTICS_DYNAMIC_BASE;
  if (config->highEntropyVA)
    pe->DLLCharacteristics |= IMAGE_DLL_CHARACTERISTICS_HIGH_ENTROPY_VA;
  if (!config->allowBind)
    pe->DLLCharacteristics |= IMAGE_DLL_CHARACTERISTICS_NO_BIND;
  if (config->nxCompat)
    pe->DLLCharacteristics |= IMAGE_DLL_CHARACTERISTICS_NX_COMPAT;
  if (!config->allowIsolation)
    pe->DLLCharacteristics |= IMAGE_DLL_CHARACTERISTICS_NO_ISOLATION;
  if (config->guardCF != GuardCFLevel::Off)
    pe->DLLCharacteristics |= IMAGE_DLL_CHARACTERISTICS_GUARD_CF;
  if (config->integrityCheck)
    pe->DLLCharacteristics |= IMAGE_DLL_CHARACTERISTICS_FORCE_INTEGRITY;
  if (setNoSEHCharacteristic || config->noSEH)
    pe->DLLCharacteristics |= IMAGE_DLL_CHARACTERISTICS_NO_SEH;
  if (config->terminalServerAware)
    pe->DLLCharacteristics |= IMAGE_DLL_CHARACTERISTICS_TERMINAL_SERVER_AWARE;
  pe->NumberOfRvaAndSize = numberOfDataDirectory;
  // Like link.exe, SizeOfCode covers every code section, BaseOfCode is the
  // first of them and the PE32 BaseOfData is the first section after code
  // (or the end of the image if there is none).
  for (OutputSection *sec : ctx.outputSections) {
    if (!(sec->header.Characteristics & IMAGE_SCN_CNT_CODE) ||
        !sec->getVirtualSize())
      continue;
    if (!pe->BaseOfCode)
      pe->BaseOfCode = sec->getRVA();
    pe->SizeOfCode += getSectionSizeForHeader(sec);
  }
  if constexpr (std::is_same_v<PEHeaderTy, pe32_header>) {
    pe->BaseOfData = sizeOfImage;
    for (OutputSection *sec : ctx.outputSections) {
      if (!(sec->header.Characteristics & IMAGE_SCN_CNT_CODE) &&
          sec->getVirtualSize()) {
        pe->BaseOfData = sec->getRVA();
        break;
      }
    }
  }
  pe->SizeOfInitializedData = getSizeOfInitializedData();
  pe->SizeOfUninitializedData = getSizeOfUninitializedData();

  // Write data directory
  assert(!ctx.config.is64() ||
         dataDirOffset64 ==
             static_cast<size_t>(buf - buffer->getBufferStart()));
  auto *dir = reinterpret_cast<data_directory *>(buf);
  buf += sizeof(*dir) * numberOfDataDirectory;
  if (symtab.edataStart) {
    dir[EXPORT_TABLE].RelativeVirtualAddress = symtab.edataStart->getRVA();
    dir[EXPORT_TABLE].Size = symtab.edataEnd->getRVA() +
                             symtab.edataEnd->getSize() -
                             symtab.edataStart->getRVA();
    // link.exe gives the size of the .edata group it makes, which runs up to
    // the start of the next group.
    if (syntheticEdata) {
      if (Chunk *next = nextGroupChunk(symtab.edataEnd))
        dir[EXPORT_TABLE].Size = next->getRVA() - symtab.edataStart->getRVA();
    }
  }
  if (importTableStart) {
    dir[IMPORT_TABLE].RelativeVirtualAddress = importTableStart->getRVA();
    dir[IMPORT_TABLE].Size = importTableSize;
  }
  if (iatStart) {
    dir[IAT].RelativeVirtualAddress = iatStart->getRVA();
    dir[IAT].Size = iatSize;
    // link.exe gives the size of the IAT group, which runs up to the start of
    // the next group.
    if (config->linkExeLayout() && !isArm64EC(config->machine)) {
      if (PartialSection *ia = findPartialSection(
              ".idata$5", IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ)) {
        if (Chunk *next = nextGroupChunk(ia->chunks.back()))
          dir[IAT].Size = next->getRVA() - iatStart->getRVA();
      }
    }
  }
  if (rsrcSec->getVirtualSize()) {
    dir[RESOURCE_TABLE].RelativeVirtualAddress = rsrcSec->getRVA();
    dir[RESOURCE_TABLE].Size = rsrcSec->getVirtualSize();
  }
  // ARM64EC (but not ARM64X) contains x86_64 exception table in data directory.
  ChunkRange &exceptionTable =
      ctx.config.machine == ARM64EC ? hybridPdata : pdata;
  if (exceptionTable.first) {
    dir[EXCEPTION_TABLE].RelativeVirtualAddress =
        exceptionTable.first->getRVA();
    dir[EXCEPTION_TABLE].Size = exceptionTable.last->getRVA() +
                                exceptionTable.last->getSize() -
                                exceptionTable.first->getRVA();
  } else if (ctx.config.machine == ARM64EC && pdataSec->getVirtualSize()) {
    // Match link.exe: point the empty x86_64 EXCEPTION_TABLE directory to the
    // end of .pdata (Size 0) so tools like dumpbin /UNWINDINFO can inspect
    // ARM64EC unwind records.
    dir[EXCEPTION_TABLE].RelativeVirtualAddress =
        pdataSec->getRVA() + pdataSec->getVirtualSize();
    dir[EXCEPTION_TABLE].Size = 0;
  }
  size_t relocSize = relocSec->getVirtualSize();
  if (ctx.dynamicRelocs)
    relocSize -= ctx.dynamicRelocs->getSize();
  if (relocSize) {
    dir[BASE_RELOCATION_TABLE].RelativeVirtualAddress = relocSec->getRVA();
    dir[BASE_RELOCATION_TABLE].Size = relocSize;
  }
  if (ctx.alphaGlobalPointerRVA)
    dir[GLOBAL_PTR].RelativeVirtualAddress = *ctx.alphaGlobalPointerRVA;
  else if (ctx.mipsGlobalPointerRVA)
    dir[GLOBAL_PTR].RelativeVirtualAddress = *ctx.mipsGlobalPointerRVA;
  else if (ctx.ia64GlobalPointerRVA)
    dir[GLOBAL_PTR].RelativeVirtualAddress = *ctx.ia64GlobalPointerRVA;
  if (Symbol *sym = symtab.findUnderscore("_tls_used")) {
    if (Defined *b = dyn_cast<Defined>(sym)) {
      dir[TLS_TABLE].RelativeVirtualAddress = b->getRVA();
      dir[TLS_TABLE].Size = config->is64()
                                ? sizeof(object::coff_tls_directory64)
                                : sizeof(object::coff_tls_directory32);
    }
  }
  if (debugDirectory) {
    dir[DEBUG_DIRECTORY].RelativeVirtualAddress = debugDirectory->getRVA();
    dir[DEBUG_DIRECTORY].Size = debugDirectory->getSize();
  }
  if (symtab.loadConfigSym) {
    dir[LOAD_CONFIG_TABLE].RelativeVirtualAddress =
        symtab.loadConfigSym->getRVA();
    dir[LOAD_CONFIG_TABLE].Size = symtab.loadConfigSize;
    // For older loaders, link.exe gives the x86 load configuration's size as
    // 64; current ones read the structure's own Size field.
    if (config->machine == I386 && config->linkExeLayout() &&
        symtab.loadConfigSize > 64)
      dir[LOAD_CONFIG_TABLE].Size = 64;
  }
  if (!delayIdata.empty()) {
    dir[DELAY_IMPORT_DESCRIPTOR].RelativeVirtualAddress =
        delayIdata.getDirRVA();
    dir[DELAY_IMPORT_DESCRIPTOR].Size = delayIdata.getDirSize();
  }

  // Write section table
  for (OutputSection *sec : ctx.outputSections) {
    sec->writeHeaderTo(buf, config->debug);
    buf += sizeof(coff_section);
  }
  sectionTable = ArrayRef<uint8_t>(
      buf - ctx.outputSections.size() * sizeof(coff_section), buf);

  if (outputSymtab.empty() && strtab.empty())
    return;

  coff->PointerToSymbolTable = pointerToSymbolTable;
  uint32_t numberOfSymbols = outputSymtab.size();
  coff->NumberOfSymbols = numberOfSymbols;
  auto *symbolTable = reinterpret_cast<coff_symbol16 *>(
      buffer->getBufferStart() + coff->PointerToSymbolTable);
  for (size_t i = 0; i != numberOfSymbols; ++i)
    symbolTable[i] = outputSymtab[i];
  // Create the string table, it follows immediately after the symbol table.
  // The first 4 bytes is length including itself.
  buf = reinterpret_cast<uint8_t *>(&symbolTable[numberOfSymbols]);
  strtab.write(buf);
}

void Writer::openFile(StringRef path) {
  buffer = CHECK(
      FileOutputBuffer::create(path, fileSize, FileOutputBuffer::F_executable),
      "failed to open " + path);
}

void Writer::createSEHTable() {
  SymbolRVASet handlers;
  for (ObjFile *file : ctx.objFileInstances) {
    if (!file->hasSafeSEH())
      Err(ctx) << "/safeseh: " << file->getName()
               << " is not compatible with SEH";
    markSymbolsForRVATable(file, file->getSXDataChunks(), handlers);
  }

  // Set the "no SEH" characteristic if there really were no handlers, or if
  // there is no load config object to point to the table of handlers.
  setNoSEHCharacteristic =
      handlers.empty() || !ctx.symtab.findUnderscore("_load_config_used");

  maybeAddRVATable(std::move(handlers), "__safe_se_handler_table",
                   "__safe_se_handler_count");
}

// Add a symbol to an RVA set. Two symbols may have the same RVA, but an RVA set
// cannot contain duplicates. Therefore, the set is uniqued by Chunk and the
// symbol's offset into that Chunk.
static void addSymbolToRVASet(SymbolRVASet &rvaSet, Defined *s) {
  Chunk *c = s->getChunk();
  if (!c)
    return;
  if (auto *sc = dyn_cast<SectionChunk>(c))
    c = sc->repl; // Look through ICF replacement.
  uint32_t off = s->getRVA() - (c ? c->getRVA() : 0);
  rvaSet.insert({c, off});
}

// Given a symbol, add it to the GFIDs table if it is a live, defined, function
// symbol in an executable section.
static void maybeAddAddressTakenFunction(SymbolRVASet &addressTakenSyms,
                                         Symbol *s) {
  if (!s)
    return;

  switch (s->kind()) {
  case Symbol::DefinedLocalImportKind:
  case Symbol::DefinedImportDataKind:
    // Defines an __imp_ pointer, so it is data, so it is ignored.
    break;
  case Symbol::DefinedCommonKind:
    // Common is always data, so it is ignored.
    break;
  case Symbol::DefinedAbsoluteKind:
    // Absolute is never code, synthetic generally isn't and usually isn't
    // determinable.
    break;
  case Symbol::DefinedSyntheticKind:
    // For EC export thunks, mark both the thunk itself and its target.
    if (auto expChunk = dyn_cast_or_null<ECExportThunkChunk>(
            cast<Defined>(s)->getChunk())) {
      addSymbolToRVASet(addressTakenSyms, cast<Defined>(s));
      addSymbolToRVASet(addressTakenSyms, expChunk->target);
    }
    break;
  case Symbol::LazyArchiveKind:
  case Symbol::LazyObjectKind:
  case Symbol::LazyDLLSymbolKind:
  case Symbol::UndefinedKind:
    // Undefined symbols resolve to zero, so they don't have an RVA. Lazy
    // symbols shouldn't have relocations.
    break;

  case Symbol::DefinedImportThunkKind:
    // Thunks are always code, include them.
    addSymbolToRVASet(addressTakenSyms, cast<Defined>(s));
    break;

  case Symbol::DefinedRegularKind: {
    // This is a regular, defined, symbol from a COFF file. Mark the symbol as
    // address taken if the symbol type is function and it's in an executable
    // section.
    auto *d = cast<DefinedRegular>(s);
    if (d->getCOFFSymbol().getComplexType() == COFF::IMAGE_SYM_DTYPE_FUNCTION) {
      SectionChunk *sc = dyn_cast<SectionChunk>(d->getChunk());
      if (sc && sc->live &&
          sc->getOutputCharacteristics() & IMAGE_SCN_MEM_EXECUTE)
        addSymbolToRVASet(addressTakenSyms, d);
    }
    break;
  }
  }
}

// Visit all relocations from all section contributions of this object file and
// mark the relocation target as address-taken.
void Writer::markSymbolsWithRelocations(ObjFile *file,
                                        SymbolRVASet &usedSymbols) {
  for (Chunk *c : file->getChunks()) {
    // We only care about live section chunks. Common chunks and other chunks
    // don't generally contain relocations.
    SectionChunk *sc = dyn_cast<SectionChunk>(c);
    if (!sc || !sc->live)
      continue;

    for (const coff_relocation &reloc : sc->getRelocs()) {
      if (ctx.target->isMetadataRelocation(reloc) ||
          ctx.target->isAddendRelocation(reloc))
        continue;
      if (ctx.config.machine == I386 &&
          reloc.Type == COFF::IMAGE_REL_I386_REL32)
        // Ignore relative relocations on x86. On x86_64 they can't be ignored
        // since they're also used to compute absolute addresses.
        continue;
      if (ctx.config.machine == ARMNT &&
          (reloc.Type == COFF::IMAGE_REL_ARM_BLX23T ||
           reloc.Type == COFF::IMAGE_REL_ARM_BRANCH24T ||
           reloc.Type == COFF::IMAGE_REL_ARM_BRANCH20T ||
           reloc.Type == COFF::IMAGE_REL_ARM_BRANCH11 ||
           reloc.Type == COFF::IMAGE_REL_ARM_BRANCH24 ||
           reloc.Type == COFF::IMAGE_REL_ARM_BLX24))
        // Direct call/branch relocations on ARMNT cannot take a function's
        // address.
        continue;

      Symbol *ref = sc->file->getSymbol(reloc.SymbolTableIndex);
      maybeAddAddressTakenFunction(usedSymbols, ref);
    }
  }
}

// Create the guard function id table. This is a table of RVAs of all
// address-taken functions. It is sorted and uniqued, just like the safe SEH
// table.
void Writer::createGuardCFTables() {
  Configuration *config = &ctx.config;

  if (config->guardCF == GuardCFLevel::Off) {
    // MSVC marks the entire image as instrumented if any input object was built
    // with /guard:cf.
    for (ObjFile *file : ctx.objFileInstances) {
      if (file->hasGuardCF()) {
        ctx.forEachSymtab([&](SymbolTable &symtab) {
          Symbol *flagSym = symtab.findUnderscore("__guard_flags");
          cast<DefinedAbsolute>(flagSym)->setVA(
              uint32_t(GuardFlags::CF_INSTRUMENTED));
        });
        break;
      }
    }
    return;
  }

  SymbolRVASet addressTakenSyms;
  SymbolRVASet giatsRVASet;
  std::vector<Symbol *> giatsSymbols;
  SymbolRVASet longJmpTargets;
  SymbolRVASet ehContTargets;
  for (ObjFile *file : ctx.objFileInstances) {
    // If the object was compiled with /guard:cf, the address taken symbols
    // are in .gfids$y sections, and the longjmp targets are in .gljmp$y
    // sections. If the object was not compiled with /guard:cf, we assume there
    // were no setjmp targets, and that all code symbols with relocations are
    // possibly address-taken.
    if (file->hasGuardCF()) {
      markSymbolsForRVATable(file, file->getGuardFidChunks(), addressTakenSyms);
      markSymbolsForRVATable(file, file->getGuardIATChunks(), giatsRVASet);
      getSymbolsFromSections(file, file->getGuardIATChunks(), giatsSymbols);
      markSymbolsForRVATable(file, file->getGuardLJmpChunks(), longJmpTargets);
    } else {
      markSymbolsWithRelocations(file, addressTakenSyms);
    }
    // If the object was compiled with /guard:ehcont, the ehcont targets are in
    // .gehcont$y sections. Otherwise, under /guard:ehcont, reject objects that
    // define live C++/SEH exception handlers without EHCont metadata (LNK2047),
    // which would otherwise fail at runtime under CET/EHCONT enforcement.
    if (file->hasGuardEHCont()) {
      markSymbolsForRVATable(file, file->getGuardEHContChunks(), ehContTargets);
    } else if ((config->guardCF & GuardCFLevel::EHCont) && !config->mingw) {
      bool hasEHHandler = false;
      for (Chunk *c : file->getChunks()) {
        auto *sc = dyn_cast<SectionChunk>(c);
        if (!sc || !sc->live)
          continue;
        StringRef secName = sc->getSectionName();
        if (secName != ".xdata" && !secName.starts_with(".xdata$"))
          continue;
        for (const coff_relocation &rel : sc->getRelocs()) {
          Symbol *sym = file->getSymbol(rel.SymbolTableIndex);
          if (!sym)
            continue;
          StringRef name = sym->getName();
          if (name == "__CxxFrameHandler3" || name == "__CxxFrameHandler4" ||
              name == "__GSHandlerCheck_EH" || name == "__GSHandlerCheck_EH4" ||
              name == "__C_specific_handler" || name == "__GSHandlerCheck_SEH") {
            hasEHHandler = true;
            break;
          }
        }
        if (hasEHHandler)
          break;
      }
      if (hasEHHandler)
        Err(ctx) << file
                 << ": object file was not compiled with /guard:ehcont "
                    "[LNK2047]";
    }
  }

  // Mark the image entry as address-taken.
  ctx.forEachSymtab([&](SymbolTable &symtab) {
    if (symtab.entry)
      maybeAddAddressTakenFunction(addressTakenSyms, symtab.entry);

    // Mark exported symbols in executable sections as address-taken.
    for (Export &e : symtab.exports)
      maybeAddAddressTakenFunction(addressTakenSyms, e.sym);
  });

  // On ARM64EC, link.exe also lists the x64 entry thunks of the entry point
  // and exports, and the import check thunks and their exit thunks, which
  // may be called indirectly.
  if (ctx.hybridSymtab) {
    SymbolTable &ecSymtab = ctx.symtab;
    auto addExpThunk = [&](Symbol *s) {
      if (!s)
        return;
      StringRef name = s->getName();
      std::optional<std::string> mangled =
          getArm64ECMangledFunctionName(name);
      Symbol *thunk = ecSymtab.find(
          "EXP+" + (mangled ? StringRef(*mangled) : name).str());
      if (auto *d = dyn_cast_or_null<Defined>(thunk))
        addSymbolToRVASet(addressTakenSyms, d);
    };
    addExpThunk(ecSymtab.entry);
    for (Export &e : ecSymtab.exports)
      if (!e.data)
        addExpThunk(e.sym);
    for (ImportFile *file : ctx.importFileInstances)
      if (file->live && file->impchkThunk) {
        addressTakenSyms.insert({file->impchkThunk, 0});
        if (auto *exitThunk =
                dyn_cast_or_null<Defined>(file->impchkThunk->exitThunk))
          addSymbolToRVASet(addressTakenSyms, exitThunk);
      }
  }

  // For each entry in the .giats table, check if it has a corresponding load
  // thunk (e.g. because the DLL that defines it will be delay-loaded) and, if
  // so, add the load thunk to the address taken (.gfids) table.
  for (Symbol *s : giatsSymbols) {
    if (auto *di = dyn_cast<DefinedImportData>(s)) {
      if (di->loadThunkSym)
        addSymbolToRVASet(addressTakenSyms, di->loadThunkSym);
    }
  }

  // Ensure sections referenced in the gfid table are 16-byte aligned.
  for (const ChunkAndOffset &c : addressTakenSyms)
    if (c.inputChunk->getAlignment() < 16)
      c.inputChunk->setAlignment(16);

  const bool setThumbBit = config->machine == ARMNT;

  maybeAddRVATable(std::move(addressTakenSyms), "__guard_fids_table",
                   "__guard_fids_count", /*hasFlag=*/false, setThumbBit);

  // Add the Guard Address Taken IAT Entry Table (.giats).
  maybeAddRVATable(std::move(giatsRVASet), "__guard_iat_table",
                   "__guard_iat_count");

  // Add the longjmp target table unless the user told us not to.
  if (config->guardCF & GuardCFLevel::LongJmp)
    maybeAddRVATable(std::move(longJmpTargets), "__guard_longjmp_table",
                     "__guard_longjmp_count", /*hasFlag=*/false, setThumbBit);

  // Add the ehcont target table unless the user told us not to.
  if (config->guardCF & GuardCFLevel::EHCont)
    maybeAddRVATable(std::move(ehContTargets), "__guard_eh_cont_table",
                     "__guard_eh_cont_count", /*hasFlag=*/false, setThumbBit);

  // Set __guard_flags, which will be used in the load config to indicate that
  // /guard:cf was enabled.
  uint32_t guardFlags = uint32_t(GuardFlags::CF_INSTRUMENTED) |
                        uint32_t(GuardFlags::CF_FUNCTION_TABLE_PRESENT);
  if (config->guardCF & GuardCFLevel::LongJmp)
    guardFlags |= uint32_t(GuardFlags::CF_LONGJUMP_TABLE_PRESENT);
  if (config->guardCF & GuardCFLevel::EHCont)
    guardFlags |= uint32_t(GuardFlags::EH_CONTINUATION_TABLE_PRESENT);
  // Like link.exe, let the delay-load helper protect the delay-load IAT,
  // which is in a section of its own (see appendImportThunks).
  // Native/kernel/driver images cannot use the user-mode delay-load helper,
  // so link.exe omits these flags unless delay-load imports are present.
  if (config->linkExeDelayLoadLayout() &&
      ((!config->driver && !config->kernel &&
        config->subsystem != IMAGE_SUBSYSTEM_NATIVE) ||
       !delayIdata.empty()))
    guardFlags |= uint32_t(GuardFlags::PROTECT_DELAYLOAD_IAT) |
                  uint32_t(GuardFlags::DELAYLOAD_IAT_IN_ITS_OWN_SECTION);
  ctx.forEachSymtab([guardFlags](SymbolTable &symtab) {
    Symbol *flagSym = symtab.findUnderscore("__guard_flags");
    cast<DefinedAbsolute>(flagSym)->setVA(guardFlags);
  });
}

// Take a list of input sections containing symbol table indices and add those
// symbols to a vector. The challenge is that symbol RVAs are not known and
// depend on the table size, so we can't directly build a set of integers.
void Writer::getSymbolsFromSections(ObjFile *file,
                                    ArrayRef<SectionChunk *> symIdxChunks,
                                    std::vector<Symbol *> &symbols) {
  for (SectionChunk *c : symIdxChunks) {
    // Skip sections discarded by linker GC. This comes up when a .gfids section
    // is associated with something like a vtable and the vtable is discarded.
    // In this case, the associated gfids section is discarded, and we don't
    // mark the virtual member functions as address-taken by the vtable.
    if (!c->live)
      continue;

    // Validate that the contents look like symbol table indices.
    ArrayRef<uint8_t> data = c->getContents();
    if (data.size() % 4 != 0) {
      Warn(ctx) << "ignoring " << c->getSectionName()
                << " symbol table index section in object " << file;
      continue;
    }

    // Read each symbol table index and check if that symbol was included in the
    // final link. If so, add it to the vector of symbols.
    ArrayRef<ulittle32_t> symIndices(
        reinterpret_cast<const ulittle32_t *>(data.data()), data.size() / 4);
    ArrayRef<Symbol *> objSymbols = file->getSymbols();
    for (uint32_t symIndex : symIndices) {
      if (symIndex >= objSymbols.size()) {
        Warn(ctx) << "ignoring invalid symbol table index in section "
                  << c->getSectionName() << " in object " << file;
        continue;
      }
      if (Symbol *s = objSymbols[symIndex]) {
        if (s->isLive())
          symbols.push_back(cast<Symbol>(s));
      }
    }
  }
}

// Take a list of input sections containing symbol table indices and add those
// symbols to an RVA table.
void Writer::markSymbolsForRVATable(ObjFile *file,
                                    ArrayRef<SectionChunk *> symIdxChunks,
                                    SymbolRVASet &tableSymbols) {
  std::vector<Symbol *> syms;
  getSymbolsFromSections(file, symIdxChunks, syms);

  for (Symbol *s : syms)
    addSymbolToRVASet(tableSymbols, cast<Defined>(s));
}

// Replace the absolute table symbol with a synthetic symbol pointing to
// tableChunk so that we can emit base relocations for it and resolve section
// relative relocations.
void Writer::maybeAddRVATable(SymbolRVASet tableSymbols, StringRef tableSym,
                              StringRef countSym, bool hasFlag,
                              bool setThumbBit) {
  if (tableSymbols.empty())
    return;

  NonSectionChunk *tableChunk;
  if (hasFlag)
    tableChunk = make<RVAFlagTableChunk>(std::move(tableSymbols), setThumbBit);
  else
    tableChunk = make<RVATableChunk>(std::move(tableSymbols), setThumbBit);
  rdataSec->addChunk(tableChunk);

  ctx.forEachSymtab([&](SymbolTable &symtab) {
    Symbol *t = symtab.findUnderscore(tableSym);
    Symbol *c = symtab.findUnderscore(countSym);
    replaceSymbol<DefinedSynthetic>(t, t->getName(), tableChunk);
    cast<DefinedAbsolute>(c)->setVA(tableChunk->getSize() / (hasFlag ? 5 : 4));
  });
}

// Create CHPE metadata chunks.
void Writer::createECChunks() {
  if (!ctx.symtab.isEC())
    return;

  for (Symbol *s : ctx.symtab.expSymbols) {
    auto sym = dyn_cast<Defined>(s);
    if (!sym || !sym->getChunk())
      continue;
    if (auto thunk = dyn_cast<ECExportThunkChunk>(sym->getChunk())) {
      hexpthkSec->addChunk(thunk);
      exportThunks.push_back({thunk, thunk->target});
    } else if (auto def = dyn_cast<DefinedRegular>(sym)) {
      // Allow section chunk to be treated as an export thunk if it looks like
      // one.
      SectionChunk *chunk = def->getChunk();
      if (!chunk->live || chunk->getMachine() != AMD64)
        continue;
      assert(sym->getName().starts_with("EXP+"));
      StringRef targetName = sym->getName().substr(strlen("EXP+"));
      // If EXP+#foo is an export thunk of a hybrid patchable function,
      // we should use the #foo$hp_target symbol as the redirection target.
      // First, try to look up the $hp_target symbol. If it can't be found,
      // assume it's a regular function and look for #foo instead.
      Symbol *targetSym = ctx.symtab.find((targetName + "$hp_target").str());
      if (!targetSym)
        targetSym = ctx.symtab.find(targetName);
      Defined *t = dyn_cast_or_null<Defined>(targetSym);
      if (t && isArm64EC(t->getChunk()->getMachine()))
        exportThunks.push_back({chunk, t});
    }
  }

  auto codeMapChunk = make<ECCodeMapChunk>(codeMap);
  rdataSec->addChunk(codeMapChunk);
  Symbol *codeMapSym = ctx.symtab.findUnderscore("__hybrid_code_map");
  replaceSymbol<DefinedSynthetic>(codeMapSym, codeMapSym->getName(),
                                  codeMapChunk);

  CHPECodeRangesChunk *ranges = make<CHPECodeRangesChunk>(exportThunks);
  rdataSec->addChunk(ranges);
  Symbol *rangesSym =
      ctx.symtab.findUnderscore("__x64_code_ranges_to_entry_points");
  replaceSymbol<DefinedSynthetic>(rangesSym, rangesSym->getName(), ranges);

  CHPERedirectionChunk *entryPoints = make<CHPERedirectionChunk>(exportThunks);
  a64xrmSec->addChunk(entryPoints);
  Symbol *entryPointsSym =
      ctx.symtab.findUnderscore("__arm64x_redirection_metadata");
  replaceSymbol<DefinedSynthetic>(entryPointsSym, entryPointsSym->getName(),
                                  entryPoints);

  for (auto thunk : ctx.symtab.sameAddressThunks) {
    // Relocation values are set later in setECSymbols.
    ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
                           thunk);
    ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
                           Arm64XRelocVal(thunk, sizeof(uint32_t)));
  }
}

// MinGW specific. Gather all relocations that are imported from a DLL even
// though the code didn't expect it to, produce the table that the runtime
// uses for fixing them up, and provide the synthetic symbols that the
// runtime uses for finding the table.
void Writer::createRuntimePseudoRelocs() {
  ctx.forEachSymtab([&](SymbolTable &symtab) {
    std::vector<RuntimePseudoReloc> rels;

    for (Chunk *c : ctx.driver.getChunks()) {
      auto *sc = dyn_cast<SectionChunk>(c);
      if (!sc || !sc->live || &sc->file->symtab != &symtab)
        continue;
      // Don't create pseudo relocations for sections that won't be
      // mapped at runtime.
      if (sc->header->Characteristics & IMAGE_SCN_MEM_DISCARDABLE)
        continue;
      sc->getRuntimePseudoRelocs(rels);
    }

    if (!ctx.config.pseudoRelocs) {
      // Not writing any pseudo relocs; if some were needed, error out and
      // indicate what required them.
      for (const RuntimePseudoReloc &rpr : rels)
        Err(ctx) << "automatic dllimport of " << rpr.sym->getName() << " in "
                 << toString(rpr.target->file)
                 << " requires pseudo relocations";
      return;
    }

    if (!rels.empty()) {
      Log(ctx) << "Writing " << Twine(rels.size())
               << " runtime pseudo relocations";
      const char *symbolName = "_pei386_runtime_relocator";
      Symbol *relocator = symtab.findUnderscore(symbolName);
      if (!relocator)
        Err(ctx)
            << "output image has runtime pseudo relocations, but the function "
            << symbolName
            << " is missing; it is needed for fixing the relocations at "
               "runtime";
    }

    PseudoRelocTableChunk *table = make<PseudoRelocTableChunk>(rels);
    rdataSec->addChunk(table);
    EmptyChunk *endOfList = make<EmptyChunk>();
    rdataSec->addChunk(endOfList);

    Symbol *headSym = symtab.findUnderscore("__RUNTIME_PSEUDO_RELOC_LIST__");
    Symbol *endSym = symtab.findUnderscore("__RUNTIME_PSEUDO_RELOC_LIST_END__");
    replaceSymbol<DefinedSynthetic>(headSym, headSym->getName(), table);
    replaceSymbol<DefinedSynthetic>(endSym, endSym->getName(), endOfList);
  });
}

// MinGW specific.
// The MinGW .ctors and .dtors lists have sentinels at each end;
// a (uintptr_t)-1 at the start and a (uintptr_t)0 at the end.
// There's a symbol pointing to the start sentinel pointer, __CTOR_LIST__
// and __DTOR_LIST__ respectively.
void Writer::insertCtorDtorSymbols() {
  ctx.forEachSymtab([&](SymbolTable &symtab) {
    AbsolutePointerChunk *ctorListHead = make<AbsolutePointerChunk>(symtab, -1);
    AbsolutePointerChunk *ctorListEnd = make<AbsolutePointerChunk>(symtab, 0);
    AbsolutePointerChunk *dtorListHead = make<AbsolutePointerChunk>(symtab, -1);
    AbsolutePointerChunk *dtorListEnd = make<AbsolutePointerChunk>(symtab, 0);
    ctorsSec->insertChunkAtStart(ctorListHead);
    ctorsSec->addChunk(ctorListEnd);
    dtorsSec->insertChunkAtStart(dtorListHead);
    dtorsSec->addChunk(dtorListEnd);

    Symbol *ctorListSym = symtab.findUnderscore("__CTOR_LIST__");
    Symbol *dtorListSym = symtab.findUnderscore("__DTOR_LIST__");
    replaceSymbol<DefinedSynthetic>(ctorListSym, ctorListSym->getName(),
                                    ctorListHead);
    replaceSymbol<DefinedSynthetic>(dtorListSym, dtorListSym->getName(),
                                    dtorListHead);
  });

  if (ctx.hybridSymtab) {
    ctorsSec->splitECChunks();
    dtorsSec->splitECChunks();
  }
}

// MinGW (really, Cygwin) specific.
// The Cygwin startup code uses __data_start__ __data_end__ __bss_start__
// and __bss_end__ to know what to copy during fork emulation.
void Writer::insertBssDataStartEndSymbols() {
  if (!dataSec->chunks.empty()) {
    Symbol *dataStartSym = ctx.symtab.find("__data_start__");
    Symbol *dataEndSym = ctx.symtab.find("__data_end__");
    Chunk *endChunk = dataSec->chunks.back();
    replaceSymbol<DefinedSynthetic>(dataStartSym, dataStartSym->getName(),
                                    dataSec->chunks.front());
    replaceSymbol<DefinedSynthetic>(dataEndSym, dataEndSym->getName(), endChunk,
                                    endChunk->getSize());
  }

  if (!bssSec->chunks.empty()) {
    Symbol *bssStartSym = ctx.symtab.find("__bss_start__");
    Symbol *bssEndSym = ctx.symtab.find("__bss_end__");
    Chunk *endChunk = bssSec->chunks.back();
    replaceSymbol<DefinedSynthetic>(bssStartSym, bssStartSym->getName(),
                                    bssSec->chunks.front());
    replaceSymbol<DefinedSynthetic>(bssEndSym, bssEndSym->getName(), endChunk,
                                    endChunk->getSize());
  }
}

// Handles /driver defaults, .def SECTIONS directives, and /section options
// to set section attributes.
void Writer::setSectionPermissions() {
  llvm::TimeTraceScope timeScope("Sections permissions");
  if (ctx.config.driver) {
    for (OutputSection *sec : ctx.outputSections) {
      if (sec->name == "INIT" || sec == rsrcSec) {
        sec->setPermissions(sec->getPermissions() | IMAGE_SCN_MEM_DISCARDABLE);
      } else if (!sec->name.starts_with("PAGE") && sec != relocSec &&
                 !sec->name.starts_with(".debug") &&
                 !(sec->header.Characteristics & IMAGE_SCN_MEM_DISCARDABLE)) {
        sec->setPermissions(sec->getPermissions() | IMAGE_SCN_MEM_NOT_PAGED);
      }
    }
  }
  for (auto &p : ctx.config.defSection) {
    StringRef name = p.first;
    const auto &perm = p.second;
    for (OutputSection *sec : ctx.outputSections)
      if (sec->name == name)
        sec->setPermissions(perm.apply(sec->getPermissions()));
  }
  for (auto &p : ctx.config.section) {
    StringRef name = p.first;
    const auto &perm = p.second;
    for (OutputSection *sec : ctx.outputSections)
      if (sec->name == name)
        sec->setPermissions(perm.apply(sec->getPermissions()));
  }
}

// Aggregate .voltbl associative sections and @vol.md code ranges into
// .rdata$voltmd before final addresses are assigned.
void Writer::populateVolatileMetadata() {
  if (!voltmdChunk)
    return;

  uint16_t minVer = UINT16_MAX;
  uint16_t maxVer = 0;
  bool foundVer = false;

  for (OutputSection *sec : ctx.outputSections) {
    if (!(sec->header.Characteristics & IMAGE_SCN_MEM_EXECUTE))
      continue;
    Chunk *rangeFirst = nullptr;
    Chunk *rangeLast = nullptr;
    auto flushRange = [&]() {
      if (rangeFirst) {
        voltmdChunk->ranges.push_back({rangeFirst, rangeLast});
        rangeFirst = rangeLast = nullptr;
      }
    };
    for (Chunk *c : sec->chunks) {
      if (c->getSize() == 0)
        continue;
      auto *sc = dyn_cast<SectionChunk>(c);
      if (sc && sc->live && sc->file && sc->file->hasVolatileMetadata()) {
        uint16_t ver = *sc->file->volMdVersion;
        minVer = std::min(minVer, ver);
        maxVer = std::max(maxVer, ver);
        foundVer = true;
        if (!rangeFirst)
          rangeFirst = c;
        rangeLast = c;
      } else {
        flushRange();
      }
    }
    flushRange();
  }

  if (foundVer) {
    voltmdChunk->minVersion = static_cast<uint16_t>(0x8000u | minVer);
    voltmdChunk->maxVersion = static_cast<uint16_t>(0x8000u | maxVer);
  }

  SymbolRVASet accessSet;
  for (ObjFile *file : ctx.objFileInstances) {
    for (const ObjFile::VolTblEntry &entry : file->getVolTblEntries()) {
      SectionChunk *parent = entry.parent;
      SectionChunk *voltbl = entry.voltbl;
      if (!parent || !parent->live || !voltbl || !voltbl->live)
        continue;
      SectionChunk *target = parent->repl;
      if (!target || !target->live)
        continue;
      ArrayRef<uint8_t> data = voltbl->getContents();
      uint32_t width = voltbl->getAlignment();
      if (width != 1 && width != 2 && width != 4)
        continue;
      if (data.size() % width != 0)
        continue;
      size_t count = data.size() / width;
      for (size_t i = 0; i != count; ++i) {
        uint32_t off = 0;
        if (width == 1)
          off = data[i];
        else if (width == 2)
          off = read16le(data.data() + i * 2);
        else
          off = read32le(data.data() + i * 4);
        if (off < target->getSize())
          accessSet.insert({target, off});
      }
    }
  }
  voltmdChunk->accesses.assign(accessSet.begin(), accessSet.end());
}

// Set symbols used by ARM64EC metadata.
void Writer::setECSymbols() {
  if (!ctx.symtab.isEC())
    return;

  llvm::stable_sort(exportThunks, [](const std::pair<Chunk *, Defined *> &a,
                                     const std::pair<Chunk *, Defined *> &b) {
    return a.first->getRVA() < b.first->getRVA();
  });

  ChunkRange &chpePdata = ctx.config.machine == ARM64X ? hybridPdata : pdata;
  Symbol *rfeTableSym = ctx.symtab.findUnderscore("__arm64x_extra_rfe_table");
  if (chpePdata.first) {
    replaceSymbol<DefinedSynthetic>(rfeTableSym, "__arm64x_extra_rfe_table",
                                    chpePdata.first);
    Symbol *rfeSizeSym =
        ctx.symtab.findUnderscore("__arm64x_extra_rfe_table_size");
    cast<DefinedAbsolute>(rfeSizeSym)
        ->setVA(chpePdata.last->getRVA() + chpePdata.last->getSize() -
                chpePdata.first->getRVA());
  } else if (ctx.config.machine == ARM64X && pdata.first && pdata.last) {
    // Match link.exe: when an ARM64X image has ARM64/ARM64EC .pdata but no
    // x86_64 .pdata, point ExtraRFETable to the end of .pdata (Size 0) so
    // tools like dumpbin /UNWINDINFO can inspect hybrid unwind tables.
    replaceSymbol<DefinedSynthetic>(
        rfeTableSym, "__arm64x_extra_rfe_table", pdata.last,
        static_cast<uint32_t>(pdata.last->getSize()));
  } else {
    replaceSymbol<DefinedSynthetic>(rfeTableSym, "__arm64x_extra_rfe_table",
                                    nullptr);
  }

  Symbol *rangesCountSym =
      ctx.symtab.findUnderscore("__x64_code_ranges_to_entry_points_count");
  cast<DefinedAbsolute>(rangesCountSym)->setVA(exportThunks.size());

  Symbol *entryPointCountSym =
      ctx.symtab.findUnderscore("__arm64x_redirection_metadata_count");
  cast<DefinedAbsolute>(entryPointCountSym)->setVA(exportThunks.size());

  Symbol *iatSym = ctx.symtab.findUnderscore("__hybrid_auxiliary_iat");
  replaceSymbol<DefinedSynthetic>(iatSym, "__hybrid_auxiliary_iat",
                                  idata.auxIat.empty() ? nullptr
                                                       : idata.auxIat.front());

  Symbol *iatCopySym = ctx.symtab.findUnderscore("__hybrid_auxiliary_iat_copy");
  replaceSymbol<DefinedSynthetic>(
      iatCopySym, "__hybrid_auxiliary_iat_copy",
      idata.auxIatCopy.empty() ? nullptr : idata.auxIatCopy.front());

  Symbol *delayIatSym =
      ctx.symtab.findUnderscore("__hybrid_auxiliary_delayload_iat");
  replaceSymbol<DefinedSynthetic>(
      delayIatSym, "__hybrid_auxiliary_delayload_iat",
      delayIdata.getAuxIat().empty() ? nullptr
                                     : delayIdata.getAuxIat().front());

  Symbol *delayIatCopySym =
      ctx.symtab.findUnderscore("__hybrid_auxiliary_delayload_iat_copy");
  replaceSymbol<DefinedSynthetic>(
      delayIatCopySym, "__hybrid_auxiliary_delayload_iat_copy",
      delayIdata.getAuxIatCopy().empty() ? nullptr
                                         : delayIdata.getAuxIatCopy().front());

  if (ctx.config.machine == ARM64X) {
    // For the hybrid image, set the alternate entry point to the EC entry
    // point. In the hybrid view, it is swapped to the native entry point
    // using ARM64X relocations.
    if (auto altEntrySym = cast_or_null<Defined>(ctx.symtab.entry)) {
      // If the entry is an EC export thunk, use its target instead.
      if (auto thunkChunk =
              dyn_cast<ECExportThunkChunk>(altEntrySym->getChunk()))
        altEntrySym = thunkChunk->target;
      ctx.symtab.findUnderscore("__arm64x_native_entrypoint")
          ->replaceKeepingName(altEntrySym, sizeof(SymbolUnion));
    }

    if (ctx.symtab.edataStart)
      ctx.dynamicRelocs->set(
          dataDirOffset64 + EXPORT_TABLE * sizeof(data_directory) +
              offsetof(data_directory, Size),
          ctx.symtab.edataEnd->getRVA() - ctx.symtab.edataStart->getRVA() +
              ctx.symtab.edataEnd->getSize());
    if (hybridPdata.first)
      ctx.dynamicRelocs->set(
          dataDirOffset64 + EXCEPTION_TABLE * sizeof(data_directory) +
              offsetof(data_directory, Size),
          hybridPdata.last->getRVA() - hybridPdata.first->getRVA() +
              hybridPdata.last->getSize());
    if (chpeSym && pdata.first)
      ctx.dynamicRelocs->set(
          chpeSym->getRVA() + offsetof(chpe_metadata, ExtraRFETableSize),
          pdata.last->getRVA() + pdata.last->getSize() - pdata.first->getRVA());
  }

  for (SameAddressThunkARM64EC *thunk : ctx.symtab.sameAddressThunks)
    thunk->setDynamicRelocs(ctx);
}

// Write section contents to a mmap'ed file.
void Writer::writeSections() {
  llvm::TimeTraceScope timeScope("Write sections");
  uint8_t *buf = buffer->getBufferStart();
  for (OutputSection *sec : ctx.outputSections) {
    uint8_t *secBuf = buf + sec->getFileOff();
    // link.exe fills the padding after a code contribution with int3, in any
    // section, and other padding (including the file alignment padding at
    // the end of a section) with zeros.
    if (ctx.config.linkExeLayout() &&
        (ctx.config.machine == AMD64 || ctx.config.machine == I386)) {
      uint32_t rawSize = sec->getRawSize();
      Chunk *prev = nullptr;
      uint32_t prevEnd = 0;
      for (Chunk *c : sec->chunks) {
        uint32_t off = c->getRVA() - sec->getRVA();
        if (off >= rawSize)
          break;
        // Only padding between two contributions is filled; padding before
        // empty groups at the end of the section stays zero.
        // /functionpadmin and /exportpadmin padding before a function is int3.
        bool hotPatchPad = getChunkFunctionPadding(sec, c) != 0;
        if (off > prevEnd && c->getSize() &&
            (hotPatchPad ||
             (prev && (prev->getOutputCharacteristics() &
                       (IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE)))))
          memset(secBuf + prevEnd, 0xCC, off - prevEnd);
        if (c->getSize()) {
          prev = c;
          prevEnd = std::min(off + static_cast<uint32_t>(c->getSize()), rawSize);
        }
      }
    } else if ((sec->header.Characteristics & IMAGE_SCN_CNT_CODE) &&
        (ctx.config.machine == AMD64 || ctx.config.machine == I386 ||
         ctx.config.machine == ALPHA ||
         ctx.config.machine == IMAGE_FILE_MACHINE_ALPHA64)) {
      uint32_t prevEnd = 0;
      uint32_t rawSize = sec->getRawSize();
      auto fillCodeGap = [&](uint32_t begin, uint32_t end) {
        if (ctx.config.machine == ALPHA ||
            ctx.config.machine == IMAGE_FILE_MACHINE_ALPHA64) {
          uint32_t aligned = alignTo(begin, 4);
          if (aligned > begin)
            memset(secBuf + begin, 0, std::min(aligned, end) - begin);
          for (uint32_t i = aligned; i + 4 <= end; i += 4)
            write32le(secBuf + i, 0x2ffe0000);
          if (aligned < end) {
            uint32_t tail = end - (end - aligned) % 4;
            if (tail < end)
              memset(secBuf + tail, 0, end - tail);
          }
          return;
        }
        memset(secBuf + begin, 0xCC, end - begin);
      };
      for (Chunk *c : sec->chunks) {
        uint32_t off = c->getRVA() - sec->getRVA();
        // Chunks without data (e.g., .bss) have virtual addresses beyond
        // rawSize; stop filling when we reach the end of raw data.
        if (off >= rawSize)
          break;
        fillCodeGap(prevEnd, off);
        prevEnd = std::min(off + static_cast<uint32_t>(c->getSize()), rawSize);
      }
      fillCodeGap(prevEnd, rawSize);
    }

    parallelForEach(sec->chunks, [&](Chunk *c) {
      uint8_t *buf = secBuf + c->getRVA() - sec->getRVA();
      c->writeTo(buf);

      // Write the offset to EC entry thunk preceding section contents. The low
      // bit is always set, so it's effectively an offset from the last byte of
      // the offset.
      if (Defined *entryThunk = c->getEntryThunk())
        write32le(buf - sizeof(uint32_t),
                  entryThunk->getRVA() - c->getRVA() + 1);
    });
  }
}

void Writer::writeBuildId() {
  llvm::TimeTraceScope timeScope("Write build ID");

  // There are two important parts to the build ID.
  // 1) If building with debug info, the COFF debug directory contains a
  //    timestamp as well as a Guid and Age of the PDB.
  // 2) In all cases, the PE COFF file header also contains a timestamp.
  // For reproducibility, instead of a timestamp we want to use a hash of the
  // PE contents.
  Configuration *config = &ctx.config;
  bool generateSyntheticBuildId = config->buildIDHash == BuildIDHash::Binary;
  if (generateSyntheticBuildId) {
    assert(buildId && "BuildId is not set!");
    // BuildId->BuildId was filled in when the PDB was written.
  }

  // At this point the only fields in the COFF file which remain unset are the
  // "timestamp" in the COFF file header, and the ones in the coff debug
  // directory.  Now we can hash the file and write that hash to the various
  // timestamp fields in the file.
  StringRef outputFileData(
      reinterpret_cast<const char *>(buffer->getBufferStart()),
      buffer->getBufferSize());

  uint32_t timestamp = config->timestamp;

  if (config->repro) {
    // Mask PDBAge from the PE reproducibility hash so that incrementing PDBAge
    // does not alter PE TimeDateStamp or the Repro debug directory payload.
    uint32_t savedAge = 0;
    bool maskAge =
        buildId && buildId->buildId &&
        buildId->buildId->Signature.CVSignature == OMF::Signature::PDB70;
    if (maskAge) {
      savedAge = buildId->buildId->PDB70.Age;
      buildId->buildId->PDB70.Age = 0;
    }

    std::array<uint8_t, 32> reproHash = SHA256::hash(ArrayRef<uint8_t>(
        buffer->getBufferStart(), buffer->getBufferSize()));

    if (maskAge)
      buildId->buildId->PDB70.Age = savedAge;

    if (generateSyntheticBuildId) {
      buildId->buildId->PDB70.CVSignature = OMF::Signature::PDB70;
      buildId->buildId->PDB70.Age = 1;
      memcpy(buildId->buildId->PDB70.Signature, reproHash.data(), 16);
    } else if (buildId && buildId->buildId &&
               buildId->buildId->Signature.CVSignature ==
                   OMF::Signature::PDB70) {
      // Match link.exe: bytes [0..15] of the 32-byte Repro hash equal PDBGUID.
      memcpy(reproHash.data(), buildId->buildId->PDB70.Signature, 16);
    }

    // Match link.exe: bytes [28..31] equal PE TimeDateStamp (little-endian).
    timestamp = read32le(&reproHash[28]);

    if (reproRecord && reproRecord->data) {
      write32le(reproRecord->data, 32);
      memcpy(reproRecord->data + 4, reproHash.data(), 32);
    }
  } else if (generateSyntheticBuildId) {
    uint64_t hash = xxh3_64bits(outputFileData);
    buildId->buildId->PDB70.CVSignature = OMF::Signature::PDB70;
    buildId->buildId->PDB70.Age = 1;
    memcpy(buildId->buildId->PDB70.Signature, &hash, 8);
    // xxhash only gives us 8 bytes, so put some fixed data in the other half.
    memcpy(&buildId->buildId->PDB70.Signature[8], "LLD PDB.", 8);
  }

  if (debugDirectory)
    debugDirectory->setTimeDateStamp(timestamp);

  uint8_t *buf = buffer->getBufferStart();
  buf += dosStubSize + sizeof(PEMagic);
  object::coff_file_header *coffHeader =
      reinterpret_cast<coff_file_header *>(buf);
  coffHeader->TimeDateStamp = timestamp;
}

// Sort .pdata section contents according to PE/COFF spec 5.5.
template <typename T>
void Writer::sortExceptionTable(const ChunkRange &exceptionTable) {
  if (!exceptionTable.first)
    return;

  // We assume .pdata contains function table entries only.
  auto bufAddr = [&](Chunk *c) {
    OutputSection *os = ctx.getOutputSection(c);
    return buffer->getBufferStart() + os->getFileOff() + c->getRVA() -
           os->getRVA();
  };
  uint8_t *begin = bufAddr(exceptionTable.first);
  uint8_t *end = bufAddr(exceptionTable.last) + exceptionTable.last->getSize();
  if ((end - begin) % sizeof(T) != 0) {
    Fatal(ctx) << "unexpected .pdata size: " << (end - begin)
               << " is not a multiple of " << sizeof(T);
  }

  // Use the remaining fields to break ties so the two sort paths lay out
  // entries with the same begin address identically.
  auto compare = [](const auto &a, const auto &b) {
    return a.sortKey() < b.sortKey();
  };

  // If the FIXUP stream isn't requested, sort in place to avoid allocating
  // a copy and a permutation map. The FIXUP stream needs that map to describe
  // the final RVAs of relocations within .pdata entries.
  if (!ctx.config.emitFixupStream()) {
    parallelSort(MutableArrayRef<T>(reinterpret_cast<T *>(begin),
                                    reinterpret_cast<T *>(end)),
                 compare);
    return;
  }

  // Entries can share a begin address, so carry their identities through
  // the sort rather than matching them by address afterward.
  MutableArrayRef<T> entries(reinterpret_cast<T *>(begin),
                             (end - begin) / sizeof(T));
  struct IndexedEntry {
    T entry;
    uint32_t oldIndex;

    // Keep the relative order of byte-identical entries for FIXUP remapping.
    auto sortKey() const { return std::tuple(entry.sortKey(), oldIndex); }
  };
  std::vector<IndexedEntry> sorted;
  sorted.reserve(entries.size());
  for (auto [i, entry] : llvm::enumerate(entries))
    sorted.push_back({entry, static_cast<uint32_t>(i)});

  parallelSort(sorted, compare);

  COFFLinkerContext::PdataSortMap map{exceptionTable.first->getRVA(), sizeof(T),
                                      std::vector<uint32_t>(entries.size())};
  for (auto [i, entry] : llvm::enumerate(sorted)) {
    entries[i] = entry.entry;
    map.oldToNew[entry.oldIndex] = static_cast<uint32_t>(i);
  }
  ctx.pdataSortMaps.push_back(std::move(map));
}

void Writer::sortRISCV64ExceptionTable(ChunkRange &exceptionTable) {
  struct EntryRISCV64 {
    ulittle32_t begin, end, unwind;

    auto sortKey() const { return std::tie(begin, end, unwind); }
  };

  sortExceptionTable<EntryRISCV64>(exceptionTable);
  if (!exceptionTable.first)
    return;

  auto bufAddr = [&](Chunk *c) {
    OutputSection *os = ctx.getOutputSection(c);
    return buffer->getBufferStart() + os->getFileOff() + c->getRVA() -
           os->getRVA();
  };
  auto findSection = [&](uint32_t rva) -> OutputSection * {
    for (OutputSection *sec : ctx.outputSections)
      if (rva >= sec->getRVA() &&
          uint64_t(rva) < uint64_t(sec->getRVA()) + sec->getVirtualSize())
        return sec;
    return nullptr;
  };

  uint8_t *begin = bufAddr(exceptionTable.first);
  uint8_t *end = bufAddr(exceptionTable.last) + exceptionTable.last->getSize();
  ArrayRef<EntryRISCV64> entries(reinterpret_cast<EntryRISCV64 *>(begin), reinterpret_cast<EntryRISCV64 *>(end));
  uint32_t previousEnd = 0;
  for (size_t i = 0; i != entries.size(); ++i) {
    uint32_t functionBegin = entries[i].begin;
    uint32_t functionEnd = entries[i].end;
    uint32_t unwind = entries[i].unwind;
    auto fail = [&](const Twine &message) {
      Fatal(ctx) << "invalid RISC-V64 .pdata record " << i << ": "
                 << message;
    };

    if ((functionBegin | functionEnd) & 1)
      fail("function range is not two-byte aligned");
    if (functionBegin >= functionEnd)
      fail("function range is empty or reversed");
    if (i && functionBegin < previousEnd)
      fail("function range overlaps the previous record");
    if (unwind & 3)
      fail("unwind-data RVA is not four-byte aligned");

    OutputSection *beginSection = findSection(functionBegin);
    OutputSection *endSection = findSection(functionEnd - 1);
    if (!beginSection || beginSection != endSection ||
        !beginSection->isCodeSection())
      fail("function range is outside one executable code section");

    OutputSection *unwindSection = findSection(unwind);
    if (!unwindSection ||
        uint64_t(unwind) + RISCVWinEH::UnwindHeaderSize >
            uint64_t(unwindSection->getRVA()) + unwindSection->getRawSize())
      fail("unwind-data RVA is outside initialized image data");
    uint32_t unwindPermissions = unwindSection->getPermissions();
    if (!(unwindPermissions & IMAGE_SCN_MEM_READ) ||
        (unwindPermissions & IMAGE_SCN_MEM_WRITE))
      fail("unwind data is not in a read-only section");

    uint64_t unwindOff = uint64_t(unwind) - unwindSection->getRVA();
    ArrayRef<uint8_t> unwindData(
        buffer->getBufferStart() + unwindSection->getFileOff() + unwindOff,
        unwindSection->getRawSize() - unwindOff);
    if (Expected<RISCVWinEH::DecodedUnwindInfo> decoded =
            RISCVWinEH::decodeUnwindInfo(unwindData,
                                         functionEnd - functionBegin,
                                         /*Relocatable=*/false);
        !decoded)
      fail(toString(decoded.takeError()));

    previousEnd = functionEnd;
  }
}

// Sort .pdata section contents according to PE/COFF spec 5.5.
void Writer::sortExceptionTables() {
  llvm::TimeTraceScope timeScope("Sort exception table");

  struct EntryX64 {
    ulittle32_t begin, end, unwind;

    auto sortKey() const { return std::tie(begin, end, unwind); }
  };
  struct EntryArm {
    ulittle32_t begin, unwind;

    auto sortKey() const { return std::tie(begin, unwind); }
  };
  struct EntryRISC {
    ulittle32_t begin, end, exceptionHandler, handlerData, prologEnd;

    auto sortKey() const {
      return std::tie(begin, end, exceptionHandler, handlerData, prologEnd);
    }
  };
  struct EntryAlpha64 {
    ulittle64_t begin, end, exceptionHandler, handlerData, prologEnd;

    auto sortKey() const {
      return std::tie(begin, end, exceptionHandler, handlerData, prologEnd);
    }
  };

  switch (ctx.config.machine) {
  case AMD64:
  case IMAGE_FILE_MACHINE_IA64:
    sortExceptionTable<EntryX64>(pdata);
    break;
  case IMAGE_FILE_MACHINE_ALPHA64:
    if (ntuwImage) {
      sortExceptionTable<EntryArm>(pdata);
      break;
    }
    if (pdataOrder.empty()) {
      sortExceptionTable<EntryAlpha64>(pdata);
      break;
    }
    {
      OutputSection *os = ctx.getOutputSection(pdata.first);
      auto *entries = reinterpret_cast<EntryAlpha64 *>(
          buffer->getBufferStart() + os->getFileOff() + pdata.first->getRVA() -
          os->getRVA());
      std::vector<EntryAlpha64> original(entries, entries + pdataOrder.size());
      for (size_t i = 0, e = pdataOrder.size(); i != e; ++i)
        entries[i] = original[pdataOrder[i]];
    }
    break;
  case IMAGE_FILE_MACHINE_POWERPC:
  case IMAGE_FILE_MACHINE_ALPHA:
  case IMAGE_FILE_MACHINE_R4000:
    if (ntuwImage) {
      sortExceptionTable<EntryArm>(pdata);
      break;
    }
    if (pdataOrder.empty()) {
      sortExceptionTable<EntryRISC>(pdata);
      break;
    }
    {
      // Apply the order the base relocations were laid out for.
      OutputSection *os = ctx.getOutputSection(pdata.first);
      auto *entries = reinterpret_cast<EntryRISC *>(buffer->getBufferStart() + os->getFileOff() + pdata.first->getRVA() - os->getRVA());
      std::vector<EntryRISC> original(entries, entries + pdataOrder.size());
      for (size_t i = 0, e = pdataOrder.size(); i != e; ++i)
        entries[i] = original[pdataOrder[i]];
    }
    break;
  case RISCV64:
    sortRISCV64ExceptionTable(pdata);
    break;
  case ARM64EC:
  case ARM64X:
    sortExceptionTable<EntryX64>(hybridPdata);
    [[fallthrough]];
  case ARMNT:
  case ARM64:
    sortExceptionTable<EntryArm>(pdata);
    break;
  default:
    if (pdata.first)
      ctx.e.errs() << "warning: don't know how to handle .pdata\n";
    break;
  }
}

// The CRT section contains, among other things, the array of function
// pointers that initialize every global variable that is not trivially
// constructed. The CRT calls them one after the other prior to invoking
// main().
//
// As per C++ spec, 3.6.2/2.3,
// "Variables with ordered initialization defined within a single
// translation unit shall be initialized in the order of their definitions
// in the translation unit"
//
// It is therefore critical to sort the chunks containing the function
// pointers in the order that they are listed in the object file (top to
// bottom), otherwise global objects might not be initialized in the
// correct order.
void Writer::sortCRTSectionChunks(std::vector<Chunk *> &chunks) {
  auto sectionChunkOrder = [](const Chunk *a, const Chunk *b) {
    auto sa = dyn_cast<SectionChunk>(a);
    auto sb = dyn_cast<SectionChunk>(b);
    assert(sa && sb && "Non-section chunks in CRT section!");

    StringRef sAObj = sa->file->mb.getBufferIdentifier();
    StringRef sBObj = sb->file->mb.getBufferIdentifier();

    return sAObj == sBObj && sa->getSectionNumber() < sb->getSectionNumber();
  };
  llvm::stable_sort(chunks, sectionChunkOrder);

  if (ctx.config.verbose) {
    for (auto &c : chunks) {
      auto sc = dyn_cast<SectionChunk>(c);
      Log(ctx) << "  " << sc->file->mb.getBufferIdentifier().str()
               << ", SectionID: " << sc->getSectionNumber();
    }
  }
}

OutputSection *Writer::findSection(StringRef name) {
  for (OutputSection *sec : ctx.outputSections)
    if (sec->name == name)
      return sec;
  return nullptr;
}

// Like link.exe, count each section's virtual size rounded up to the file
// alignment, so that, e.g., a .data holding only merged .bss counts.
uint32_t Writer::getSectionSizeForHeader(OutputSection *s) {
  if (!ctx.config.linkExeLayout())
    return s->getRawSize();
  return alignTo(s->getVirtualSize(), ctx.config.fileAlign);
}

uint32_t Writer::getSizeOfInitializedData() {
  uint32_t res = 0;
  for (OutputSection *s : ctx.outputSections)
    if (s->header.Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA)
      res += getSectionSizeForHeader(s);
  return res;
}

uint32_t Writer::getSizeOfUninitializedData() {
  uint32_t res = 0;
  if (!ctx.config.linkExeLayout())
    return res;
  for (OutputSection *s : ctx.outputSections)
    if (s->header.Characteristics & IMAGE_SCN_CNT_UNINITIALIZED_DATA)
      res += getSectionSizeForHeader(s);
  return res;
}

// Add base relocations to .reloc section.
void Writer::addBaserels() {
  if (!ctx.config.relocatable)
    return;
  std::vector<Baserel> v;
  for (OutputSection *sec : ctx.outputSections) {
    uint32_t chars = sec->header.Characteristics;
    // Debug sections can be stripped after linking. Other discardable
    // sections may contain initialization code or data that needs relocation.
    if (sec == relocSec ||
        ((chars & IMAGE_SCN_MEM_DISCARDABLE) &&
         sec->name.starts_with(".debug")))
      continue;
    llvm::TimeTraceScope timeScope("Base relocations: ", sec->name);
    // Collect all locations for base relocations.
    for (Chunk *c : sec->chunks)
      c->getBaserels(&v);
    if (hasAbsolutePdata() && pdata.first && llvm::is_contained(sec->chunks, pdata.first))
      orderAbsolutePdata(sec, v);
    // Add the addresses to .reloc section.
    if (!v.empty())
      addBaserelBlocks(v);
    v.clear();
  }
  // Without /opt:ref, ARM link.exe keeps a .reloc section for a branch into
  // another input section even when there is nothing to relocate, as a single
  // empty block for page 0.
  if (relocSec->chunks.empty() && ctx.config.machine == ARMNT &&
      !ctx.config.doGC && hasCrossSectionBranch())
    relocSec->addChunk(make<BaserelChunk>(0, nullptr, nullptr));
}

// PowerPC, Alpha and MIPS function table entries hold absolute addresses, so
// every nonzero field carries a base relocation. Sorting the table moves the
// fields; the relocations have to move with them.
bool Writer::isNTRISCMachine() const {
  switch (ctx.config.machine) {
  case IMAGE_FILE_MACHINE_POWERPC:
  case IMAGE_FILE_MACHINE_ALPHA:
  case IMAGE_FILE_MACHINE_ALPHA64:
  case IMAGE_FILE_MACHINE_R4000:
    return true;
  default:
    return false;
  }
}

/// Replaces the .pdata of each legacy object in an NTUW image with 8-byte
/// entries that point to UNW_Legacy records, which embed the NT 4.0 entries.
void Writer::embedLegacyPdata() {
  std::vector<Chunk *> chunks;
  DenseSet<Chunk *> replaced;
  for (Chunk *c : pdataSec->chunks) {
    auto *sc = dyn_cast<SectionChunk>(c);
    if (!sc || !sc->file || sc->file->usesNTUW) {
      chunks.push_back(c);
      continue;
    }
    if (ctx.config.machine == IMAGE_FILE_MACHINE_ALPHA64) {
      Err(ctx) << toString(sc->file)
               << ": cannot embed AXP64 .pdata in an NTUW image";
      continue;
    }
    if (sc->getSize() % NTRISCWinEH::LegacyEntrySize) {
      Err(ctx) << toString(sc->file)
               << ": NT 4.0 .pdata size is not a multiple of 20";
      continue;
    }
    sc->live = false;
    replaced.insert(sc);
    if (!sc->getSize())
      continue;
    auto *records = make<NTUWLegacyRecordsChunk>(ctx, sc);
    rdataSec->addChunk(records);
    chunks.push_back(make<NTUWLegacyPdataChunk>(records));
  }
  if (!replaced.empty()) {
    for (PartialSection *ps : pdataSec->contribSections)
      llvm::erase_if(ps->chunks,
                     [&](Chunk *c) { return replaced.contains(c); });
  }
  pdataSec->chunks = std::move(chunks);
}

bool Writer::hasAbsolutePdata() const {
  if (ntuwImage)
    return false;
  switch (ctx.config.machine) {
  case IMAGE_FILE_MACHINE_POWERPC:
  case IMAGE_FILE_MACHINE_ALPHA:
  case IMAGE_FILE_MACHINE_ALPHA64:
  case IMAGE_FILE_MACHINE_R4000:
    return true;
  default:
    return false;
  }
}

// Fix the sorted order of the function table from the relocated begin
// addresses and move the table's base relocations to the sorted positions.
// sortExceptionTables applies the same order to the written table.
void Writer::orderAbsolutePdata(OutputSection *sec, std::vector<Baserel> &v) {
  const bool isAlpha64 = ctx.config.machine == IMAGE_FILE_MACHINE_ALPHA64;
  const uint32_t entrySize = isAlpha64 ? 40 : 20;
  const uint32_t addrSize = isAlpha64 ? 8 : 4;
  uint32_t begin = pdata.first->getRVA();
  uint32_t end = pdata.last->getRVA() + pdata.last->getSize();
  if ((end - begin) % entrySize != 0)
    Fatal(ctx) << "unexpected .pdata size: " << (end - begin)
               << " is not a multiple of " << entrySize;

  auto isAbsolutePdataReloc = [](MachineTypes machine, uint16_t type) {
    switch (machine) {
    case IMAGE_FILE_MACHINE_ALPHA:
      return type == IMAGE_REL_ALPHA_REFLONG;
    case IMAGE_FILE_MACHINE_ALPHA64:
      return type == IMAGE_REL_ALPHA_REFQUAD;
    case IMAGE_FILE_MACHINE_R4000:
      return type == IMAGE_REL_MIPS_REFWORD;
    case IMAGE_FILE_MACHINE_POWERPC:
      return (type & IMAGE_REL_PPC_TYPEMASK) == IMAGE_REL_PPC_ADDR32;
    default:
      return false;
    }
  };

  // Begin addresses as sortExceptionTable would read them after relocation.
  uint32_t count = (end - begin) / entrySize;
  std::vector<std::pair<uint64_t, uint32_t>> keys(count);
  for (uint32_t i = 0; i != count; ++i)
    keys[i] = {0, i};
  bool inRange = false;
  for (Chunk *c : sec->chunks) {
    if (c == pdata.first)
      inRange = true;
    if (!inRange)
      continue;
    if ((c->getRVA() - begin) % entrySize != 0 || c->getSize() % entrySize != 0)
      Fatal(ctx) << "misaligned .pdata chunk; cannot synchronize base "
                    "relocations";
    uint32_t base = (c->getRVA() - begin) / entrySize;
    if (auto *sc = dyn_cast<SectionChunk>(c)) {
      ArrayRef<uint8_t> contents = sc->getContents();
      if (contents.size() % entrySize != 0)
        Fatal(ctx) << "misaligned .pdata section contents; cannot synchronize "
                      "base relocations";
      for (uint32_t off = 0; off + entrySize <= contents.size();
           off += entrySize)
        keys[base + off / entrySize].first =
            isAlpha64 ? read64le(contents.data() + off)
                      : read32le(contents.data() + off);
      for (const coff_relocation &rel : sc->getRelocs()) {
        if (ctx.target->isMetadataRelocation(rel) ||
            !isAbsolutePdataReloc(sc->getMachine(), rel.Type))
          continue;
        if (rel.VirtualAddress % entrySize != 0 ||
            rel.VirtualAddress + addrSize > contents.size())
          continue;
        auto *target =
            dyn_cast_or_null<Defined>(sc->file->getSymbol(rel.SymbolTableIndex));
        if (!target || isa<DefinedAbsolute>(target))
          continue;
        uint64_t addend = isAlpha64
                              ? read64le(contents.data() + rel.VirtualAddress)
                              : read32le(contents.data() + rel.VirtualAddress);
        uint64_t va = ctx.config.imageBase + target->getRVA() + addend;
        keys[base + rel.VirtualAddress / entrySize].first =
            isAlpha64 ? va : uint32_t(va);
      }
    } else if (auto *nsc = dyn_cast<NonSectionChunk>(c)) {
      std::optional<uint64_t> beginVA =
          nsc->getAbsolutePdataBegin(ctx.config.imageBase);
      if (!beginVA || c->getSize() != entrySize)
        Fatal(ctx) << "unsupported synthetic .pdata chunk; cannot synchronize "
                      "base relocations";
      keys[base].first = isAlpha64 ? *beginVA : uint32_t(*beginVA);
    }
    if (c == pdata.last)
      break;
  }

  llvm::stable_sort(keys, [](const auto &a, const auto &b) { return a.first < b.first; });
  std::vector<uint32_t> position(count);
  pdataOrder.resize(count);
  for (uint32_t i = 0; i != count; ++i) {
    pdataOrder[i] = keys[i].second;
    position[keys[i].second] = i;
  }
  for (Baserel &r : v)
    if (r.rva >= begin && r.rva < end)
      r.rva = begin + position[(r.rva - begin) / entrySize] * entrySize + (r.rva - begin) % entrySize;
}

// Add addresses to .reloc section. Note that addresses are grouped by page.
void Writer::addBaserelBlocks(std::vector<Baserel> &v) {
  const uint32_t mask = ~uint32_t(pageSize - 1);
  llvm::sort(v,
             [](const Baserel &x, const Baserel &y) { return x.rva < y.rva; });
  uint32_t page = v[0].rva & mask;
  size_t i = 0, j = 1;
  for (size_t e = v.size(); j < e; ++j) {
    uint32_t p = v[j].rva & mask;
    if (p == page)
      continue;
    relocSec->addChunk(make<BaserelChunk>(page, &v[i], &v[0] + j));
    i = j;
    page = p;
  }
  if (i == j)
    return;
  relocSec->addChunk(make<BaserelChunk>(page, &v[i], &v[0] + j));
}

void Writer::createDynamicRelocs() {
  if (!ctx.dynamicRelocs)
    return;

  // Adjust the Machine field in the COFF header to AMD64.
  ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint16_t),
                         coffHeaderOffset + offsetof(coff_file_header, Machine),
                         AMD64);

  if (ctx.symtab.entry != ctx.hybridSymtab->entry ||
      pdata.first != hybridPdata.first) {
    chpeSym = cast_or_null<DefinedRegular>(
        ctx.symtab.findUnderscore("__chpe_metadata"));
    if (!chpeSym)
      Warn(ctx) << "'__chpe_metadata' is missing for ARM64X target";
  }

  if (ctx.symtab.entry != ctx.hybridSymtab->entry) {
    ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
                           peHeaderOffset +
                               offsetof(pe32plus_header, AddressOfEntryPoint),
                           cast_or_null<Defined>(ctx.symtab.entry));

    // Swap the alternate entry point in the CHPE metadata.
    if (chpeSym)
      ctx.dynamicRelocs->add(
          IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
          Arm64XRelocVal(chpeSym, offsetof(chpe_metadata, AlternateEntryPoint)),
          cast_or_null<Defined>(ctx.hybridSymtab->entry));
  }

  if (ctx.symtab.edataStart != ctx.hybridSymtab->edataStart) {
    ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
                           dataDirOffset64 +
                               EXPORT_TABLE * sizeof(data_directory) +
                               offsetof(data_directory, RelativeVirtualAddress),
                           ctx.symtab.edataStart);
    // The Size value is assigned after addresses are finalized.
    ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
                           dataDirOffset64 +
                               EXPORT_TABLE * sizeof(data_directory) +
                               offsetof(data_directory, Size));
  }

  if (pdata.first != hybridPdata.first) {
    Arm64XRelocVal hybridPdataRVA =
        hybridPdata.first
            ? Arm64XRelocVal(hybridPdata.first)
            : Arm64XRelocVal(pdata.last,
                             static_cast<int32_t>(pdata.last->getSize()));
    ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
                           dataDirOffset64 +
                               EXCEPTION_TABLE * sizeof(data_directory) +
                               offsetof(data_directory, RelativeVirtualAddress),
                           hybridPdataRVA);
    // The Size value is assigned after addresses are finalized.
    ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
                           dataDirOffset64 +
                               EXCEPTION_TABLE * sizeof(data_directory) +
                               offsetof(data_directory, Size));

    // Swap ExtraRFETable in the CHPE metadata.
    if (chpeSym) {
      ctx.dynamicRelocs->add(
          IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
          Arm64XRelocVal(chpeSym, offsetof(chpe_metadata, ExtraRFETable)),
          pdata.first);
      // The Size value is assigned after addresses are finalized.
      ctx.dynamicRelocs->add(
          IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
          Arm64XRelocVal(chpeSym, offsetof(chpe_metadata, ExtraRFETableSize)));
    }
  }

  // Set the hybrid load config to the EC load config.
  ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
                         dataDirOffset64 +
                             LOAD_CONFIG_TABLE * sizeof(data_directory) +
                             offsetof(data_directory, RelativeVirtualAddress),
                         ctx.symtab.loadConfigSym);
  ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
                         dataDirOffset64 +
                             LOAD_CONFIG_TABLE * sizeof(data_directory) +
                             offsetof(data_directory, Size),
                         ctx.symtab.loadConfigSize);

  auto nativeTlsUsed =
      dyn_cast_or_null<Defined>(ctx.hybridSymtab->findUnderscore("_tls_used"));
  auto ecTlsUsed =
      dyn_cast_or_null<Defined>(ctx.symtab.findUnderscore("_tls_used"));
  if (nativeTlsUsed || ecTlsUsed) {
    ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
                           dataDirOffset64 +
                               TLS_TABLE * sizeof(data_directory) +
                               offsetof(data_directory, RelativeVirtualAddress),
                           Arm64XRelocVal(ecTlsUsed));
    if (!nativeTlsUsed || !ecTlsUsed)
      ctx.dynamicRelocs->add(
          IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE, sizeof(uint32_t),
          dataDirOffset64 + TLS_TABLE * sizeof(data_directory) +
              offsetof(data_directory, Size),
          ecTlsUsed ? sizeof(coff_tls_directory64) : 0);
  }
}

PartialSection *Writer::createPartialSection(StringRef name,
                                             uint32_t outChars) {
  PartialSection *&pSec = partialSections[{name, outChars}];
  if (pSec)
    return pSec;
  pSec = make<PartialSection>(name, outChars);
  return pSec;
}

// Under /opt:ref, ARM and ARM64 link.exe lays out the image a second time when
// a branch relocation reaches into another input section, and in that layout
// every group starts at least 4-byte aligned. Report whether that happens.
bool Writer::needsLinkExeGroupPadding() {
  return ctx.config.doGC && hasCrossSectionBranch();
}

// Whether an ARM or ARM64 branch relocation targets another input section.
bool Writer::hasCrossSectionBranch() {
  Configuration *config = &ctx.config;
  if (!config->linkExeLayout() ||
      (config->machine != ARMNT && config->machine != ARM64))
    return false;
  for (Chunk *c : ctx.driver.getChunks()) {
    auto *sc = dyn_cast<SectionChunk>(c);
    if (!sc || !sc->live)
      continue;
    for (const coff_relocation &rel : sc->getRelocs()) {
      bool branch =
          config->machine == ARMNT
              ? (rel.Type == IMAGE_REL_ARM_BRANCH20T ||
                 rel.Type == IMAGE_REL_ARM_BRANCH24T ||
                 rel.Type == IMAGE_REL_ARM_BLX23T)
              : (rel.Type == IMAGE_REL_ARM64_BRANCH26 ||
                 rel.Type == IMAGE_REL_ARM64_BRANCH19 ||
                 rel.Type == IMAGE_REL_ARM64_BRANCH14);
      if (!branch)
        continue;
      auto *d = dyn_cast_or_null<Defined>(sc->file->getSymbol(rel.SymbolTableIndex));
      if (d && d->getChunk() != sc)
        return true;
    }
  }
  return false;
}

// The chunk that starts what follows `c` in its section, for the sizes
// link.exe gives to groups: the next contribution or empty group, skipping
// zero-size markers. Null at the end of the section.
Chunk *Writer::nextGroupChunk(Chunk *c) {
  OutputSection *os = ctx.getOutputSection(c);
  if (!os)
    return nullptr;
  auto it = llvm::find(os->chunks, c);
  if (it == os->chunks.end())
    return nullptr;
  for (++it; it != os->chunks.end(); ++it)
    if ((*it)->getSize() || groupPlaceholders.contains(*it))
      return *it;
  return nullptr;
}

// Add a synthetic chunk to .rdata as part of the group `name`, where link.exe
// would put it: groups are ordered by name, and a chunk added to a group
// follows the group's input contributions.
void Writer::addRdataGroupChunks(StringRef name, Chunk *c) {
  addGroupChunk(rdataSec, name,
                IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ, c);
}

// Add a synthetic chunk to `sec` as part of the group `name`, where link.exe
// would put it: groups are ordered by name, and a chunk added to a group
// follows the group's input contributions.
void Writer::addGroupChunk(OutputSection *sec, StringRef name, uint32_t chars,
                           Chunk *c) {
  PartialSection *ps = createPartialSection(name, chars);
  std::vector<PartialSection *> &contribs = sec->contribSections;
  auto next = llvm::find_if(contribs, [&](PartialSection *p) {
    return p != ps && p->name > name && !p->chunks.empty();
  });
  auto pos = sec->chunks.end();
  if (next != contribs.end())
    pos = llvm::find(sec->chunks, (*next)->chunks.front());
  // link.exe makes the plain .rdata group before merging in .edata, and the
  // linker's other groups after.
  if (sec == rdataSec && edataPlaceholder && name == ".rdata") {
    auto e = llvm::find(sec->chunks, edataPlaceholder);
    if (e < pos)
      pos = e;
  }
  sec->chunks.insert(pos, c);
  ps->chunks.push_back(c);
  if (!llvm::is_contained(contribs, ps))
    contribs.insert(next, ps);
}

PartialSection *Writer::findPartialSection(StringRef name, uint32_t outChars) {
  auto it = partialSections.find({name, outChars});
  if (it != partialSections.end())
    return it->second;
  return nullptr;
}

void Writer::fixTlsAlignment(SymbolTable &symtab) {
  Defined *tlsSym =
      dyn_cast_or_null<Defined>(symtab.findUnderscore("_tls_used"));
  if (!tlsSym)
    return;

  OutputSection *sec = ctx.getOutputSection(tlsSym->getChunk());
  assert(sec && tlsSym->getRVA() >= sec->getRVA() &&
         "no output section for _tls_used");

  uint8_t *secBuf = buffer->getBufferStart() + sec->getFileOff();
  uint64_t tlsOffset = tlsSym->getRVA() - sec->getRVA();
  uint64_t directorySize = ctx.config.is64()
                               ? sizeof(object::coff_tls_directory64)
                               : sizeof(object::coff_tls_directory32);

  if (tlsOffset + directorySize > sec->getRawSize())
    Fatal(ctx) << "_tls_used sym is malformed";

  if (ctx.config.is64()) {
    object::coff_tls_directory64 *tlsDir =
        reinterpret_cast<object::coff_tls_directory64 *>(&secBuf[tlsOffset]);
    tlsDir->setAlignment(tlsAlignment);
  } else {
    object::coff_tls_directory32 *tlsDir =
        reinterpret_cast<object::coff_tls_directory32 *>(&secBuf[tlsOffset]);
    tlsDir->setAlignment(tlsAlignment);
  }
}

void Writer::prepareLoadConfig() {
  ctx.forEachActiveSymtab([&](SymbolTable &symtab) {
    if (!symtab.loadConfigSym)
      return;

    OutputSection *sec = ctx.getOutputSection(symtab.loadConfigSym->getChunk());
    uint8_t *secBuf = buffer->getBufferStart() + sec->getFileOff();
    uint8_t *symBuf = secBuf + (symtab.loadConfigSym->getRVA() - sec->getRVA());

    if (ctx.config.is64())
      prepareLoadConfig(symtab,
                        reinterpret_cast<coff_load_configuration64 *>(symBuf));
    else
      prepareLoadConfig(symtab,
                        reinterpret_cast<coff_load_configuration32 *>(symBuf));
  });
}

template <typename T>
void Writer::prepareLoadConfig(SymbolTable &symtab, T *loadConfig) {
  size_t loadConfigSize = loadConfig->Size;

#define RETURN_IF_NOT_CONTAINS(field)                                          \
  if (loadConfigSize < offsetof(T, field) + sizeof(T::field)) {                \
    Warn(ctx) << "'_load_config_used' structure too small to include " #field; \
    return;                                                                    \
  }

#define IF_CONTAINS(field)                                                     \
  if (loadConfigSize >= offsetof(T, field) + sizeof(T::field))

#define CHECK_VA(field, sym)                                                   \
  if (auto *s = dyn_cast<DefinedSynthetic>(symtab.findUnderscore(sym)))        \
    if (loadConfig->field != ctx.config.imageBase + s->getRVA())               \
      Warn(ctx) << #field " not set correctly in '_load_config_used'";

#define CHECK_ABSOLUTE(field, sym)                                             \
  if (auto *s = dyn_cast<DefinedAbsolute>(symtab.findUnderscore(sym)))         \
    if (loadConfig->field != s->getVA())                                       \
      Warn(ctx) << #field " not set correctly in '_load_config_used'";

  if (ctx.config.dependentLoadFlags) {
    RETURN_IF_NOT_CONTAINS(DependentLoadFlags)
    loadConfig->DependentLoadFlags = ctx.config.dependentLoadFlags;
  }

  if (ctx.dynamicRelocs) {
    IF_CONTAINS(DynamicValueRelocTableSection) {
      loadConfig->DynamicValueRelocTableSection = relocSec->sectionIndex;
      loadConfig->DynamicValueRelocTableOffset =
          ctx.dynamicRelocs->getRVA() - relocSec->getRVA();
    }
    else {
      Warn(ctx) << "'_load_config_used' structure too small to include dynamic "
                   "relocations";
    }
  }

  IF_CONTAINS(CHPEMetadataPointer) {
    // On ARM64X, only the EC version of the load config contains
    // CHPEMetadataPointer. Copy its value to the native load config.
    if (ctx.config.machine == ARM64X && !symtab.isEC() &&
        ctx.symtab.loadConfigSize >=
            offsetof(T, CHPEMetadataPointer) + sizeof(T::CHPEMetadataPointer)) {
      OutputSection *sec =
          ctx.getOutputSection(ctx.symtab.loadConfigSym->getChunk());
      uint8_t *secBuf = buffer->getBufferStart() + sec->getFileOff();
      auto hybridLoadConfig =
          reinterpret_cast<const coff_load_configuration64 *>(
              secBuf + (ctx.symtab.loadConfigSym->getRVA() - sec->getRVA()));
      loadConfig->CHPEMetadataPointer = hybridLoadConfig->CHPEMetadataPointer;
    }
  }

  if (ctx.config.guardCF == GuardCFLevel::Off)
    return;
  RETURN_IF_NOT_CONTAINS(GuardFlags)
  CHECK_VA(GuardCFFunctionTable, "__guard_fids_table")
  CHECK_ABSOLUTE(GuardCFFunctionCount, "__guard_fids_count")
  CHECK_ABSOLUTE(GuardFlags, "__guard_flags")
  IF_CONTAINS(GuardAddressTakenIatEntryCount) {
    CHECK_VA(GuardAddressTakenIatEntryTable, "__guard_iat_table")
    CHECK_ABSOLUTE(GuardAddressTakenIatEntryCount, "__guard_iat_count")
  }

  if (!(ctx.config.guardCF & GuardCFLevel::LongJmp))
    return;
  RETURN_IF_NOT_CONTAINS(GuardLongJumpTargetCount)
  CHECK_VA(GuardLongJumpTargetTable, "__guard_longjmp_table")
  CHECK_ABSOLUTE(GuardLongJumpTargetCount, "__guard_longjmp_count")

  if (!(ctx.config.guardCF & GuardCFLevel::EHCont))
    return;
  RETURN_IF_NOT_CONTAINS(GuardEHContinuationCount)
  CHECK_VA(GuardEHContinuationTable, "__guard_eh_cont_table")
  CHECK_ABSOLUTE(GuardEHContinuationCount, "__guard_eh_cont_count")

#undef RETURN_IF_NOT_CONTAINS
#undef IF_CONTAINS
#undef CHECK_VA
#undef CHECK_ABSOLUTE
}

void Writer::printSummary() {
  if (!ctx.config.showSummary)
    return;

  SmallString<256> buffer;
  raw_svector_ostream stream(buffer);

  stream << center_justify("Summary", 80) << '\n'
         << std::string(80, '-') << '\n';

  auto print = [&](uint64_t v, StringRef s) {
    stream << formatv("{0}",
                      fmt_align(formatv("{0:N}", v), AlignStyle::Right, 20))
           << " " << s << '\n';
  };

  bool hasStats = ctx.pdbStats.has_value();

  print(ctx.objFileInstances.size(),
        "Input OBJ files (expanded from all cmd-line inputs)");
  print(ctx.consumedInputsSize,
        "Size of all consumed OBJ files (non-lazy), in bytes");
  print(ctx.typeServerSourceMappings.size(), "PDB type server dependencies");
  print(ctx.precompSourceMappings.size(), "Precomp OBJ dependencies");
  print(hasStats ? ctx.pdbStats->nbTypeRecords : 0, "Input debug type records");
  print(hasStats ? ctx.pdbStats->nbTypeRecordsBytes : 0,
        "Size of all input debug type records, in bytes");
  print(hasStats ? ctx.pdbStats->nbTPIrecords : 0, "Merged TPI records");
  print(hasStats ? ctx.pdbStats->nbIPIrecords : 0, "Merged IPI records");
  print(hasStats ? ctx.pdbStats->strTabSize : 0, "Output PDB strings");
  print(hasStats ? ctx.pdbStats->globalSymbols : 0, "Global symbol records");
  print(hasStats ? ctx.pdbStats->moduleSymbols : 0, "Module symbol records");
  print(hasStats ? ctx.pdbStats->publicSymbols : 0, "Public symbol records");

  if (hasStats)
    stream << ctx.pdbStats->largeInputTypeRecs;

  Msg(ctx) << buffer;
}
