//===- COFFLinkerContext.h --------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLD_COFF_COFFLINKERCONTEXT_H
#define LLD_COFF_COFFLINKERCONTEXT_H

#include "Chunks.h"
#include "Config.h"
#include "DebugTypes.h"
#include "Driver.h"
#include "InputFiles.h"
#include "PDB.h"
#include "SymbolTable.h"
#include "Writer.h"
#include "lld/Common/CommonLinkerContext.h"
#include "lld/Common/Timer.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringMap.h"
#include <memory>

namespace lld::coff {

class TargetInfo;

class COFFLinkerContext : public CommonLinkerContext {
public:
  COFFLinkerContext();
  COFFLinkerContext(const COFFLinkerContext &) = delete;
  COFFLinkerContext &operator=(const COFFLinkerContext &) = delete;
  ~COFFLinkerContext();

  LinkerDriver driver;
  SymbolTable symtab;
  COFFOptTable optTable;

  // A native ARM64 symbol table on ARM64X target.
  std::optional<SymbolTable> hybridSymtab;

  // Returns the appropriate symbol table for the specified machine type.
  SymbolTable &getSymtab(llvm::COFF::MachineTypes machine) {
    if (hybridSymtab && machine == ARM64)
      return *hybridSymtab;
    return symtab;
  }

  // Invoke the specified callback for each symbol table.
  void forEachSymtab(std::function<void(SymbolTable &symtab)> f) {
    // If present, process the native symbol table first.
    if (hybridSymtab)
      f(*hybridSymtab);
    f(symtab);
  }

  // Invoke the specified callback for each active symbol table,
  // skipping the native symbol table on pure ARM64EC targets.
  void forEachActiveSymtab(std::function<void(SymbolTable &symtab)> f) {
    if (symtab.ctx.config.machine == ARM64X)
      f(*hybridSymtab);
    f(symtab);
  }

  std::vector<ObjFile *> objFileInstances;
  std::map<std::string, PDBInputFile *> pdbInputFileInstances;
  std::vector<ImportFile *> importFileInstances;
  std::vector<ArchiveFile *> archiveFileInstances;
  bool hadUnresolvedSymbol = false;
  // Raw .cormeta metadata payloads collected for /WINMD merging.
  std::vector<llvm::ArrayRef<uint8_t>> cormetaBlobs;
  // Raw .idlsym embedded IDL payloads collected for /MIDL processing.
  std::vector<llvm::ArrayRef<uint8_t>> idlsymBlobs;
  // The order in which archives were added, for ordering import descriptors
  // like link.exe.
  llvm::StringMap<size_t> archiveOrder;

  // When .tls is merged into another section (as link.exe merges it into
  // .rdata), section-relative relocations against TLS data stay relative to
  // the TLS template; tlsTemplateSection stands in for the .tls section.
  llvm::DenseSet<Chunk *> mergedTlsChunks;
  Chunk *tlsTemplateStart = nullptr;
  OutputSection *tlsTemplateSection = nullptr;
  std::int64_t consumedInputsSize = 0;

  MergeChunk *mergeChunkInstances[Log2MaxSectionAlignment + 1] = {};

  /// All sources of type information in the program.
  std::vector<TpiSource *> tpiSourceList;

  void addTpiSource(TpiSource *tpi) { tpiSourceList.push_back(tpi); }

  std::map<llvm::codeview::GUID, TpiSource *> typeServerSourceMappings;
  std::map<uint32_t, TpiSource *> precompSourceMappings;

  /// List of all output sections. After output sections are finalized, this
  /// can be indexed by getOutputSection.
  std::vector<OutputSection *> outputSections;

  OutputSection *getOutputSection(const Chunk *c) const {
    return c->osidx == 0 ? nullptr : outputSections[c->osidx - 1];
  }

  // Keep one permutation per sorted .pdata range, independent of symbol table.
  struct PdataSortMap {
    uint32_t baseRVA;
    uint32_t entrySize;
    std::vector<uint32_t> oldToNew;
  };
  llvm::SmallVector<PdataSortMap, 2> pdataSortMaps;

  // Fake sections for parsing bitcode files.
  FakeSection ltoTextSection;
  FakeSection ltoDataSection;
  FakeSectionChunk ltoTextSectionChunk;
  FakeSectionChunk ltoDataSectionChunk;

  // All timers used in the COFF linker.
  Timer rootTimer;
  Timer inputQueueTimer;
  Timer inputFileTimer;
  Timer openBuffersTimer;
  Timer parseArchivesTimer;
  Timer parseObjSectionsTimer;
  Timer resolveSymbolsTimer;
  Timer parseDirectivesTimer;
  Timer ltoTimer;
  Timer gcTimer;
  Timer icfTimer;

  // Writer timers.
  Timer codeLayoutTimer;
  Timer outputCommitTimer;
  Timer totalMapTimer;
  Timer symbolGatherTimer;
  Timer symbolStringsTimer;
  Timer writeTimer;

  // PDB timers.
  Timer totalPdbLinkTimer;
  Timer addObjectsTimer;
  Timer typeMergingTimer;
  Timer loadGHashTimer;
  Timer mergeGHashTimer;
  Timer symbolMergingTimer;
  Timer publicsLayoutTimer;
  Timer tpiStreamLayoutTimer;
  Timer diskCommitTimer;

  std::optional<PDBStats> pdbStats;

  Configuration config;
  std::unique_ptr<TargetInfo> target;

  // Final Alpha .sdata range and its quadword-aligned midpoint. Microsoft
  // Alpha LITERAL/GPREL32 relocations and PE's GLOBAL_PTR directory use these
  // RVAs. This remains unset for images without .sdata.
  std::optional<uint32_t> alphaGlobalPointerRVA;
  uint32_t alphaSmallDataStartRVA = 0;
  uint32_t alphaSmallDataEndRVA = 0;

  // MIPS global pointer RVA (defined at small-data base + 0x8000, or by an
  // explicit _gp symbol). Used by IMAGE_REL_MIPS_GPREL / LITERAL and PE's
  // GLOBAL_PTR directory.
  std::optional<uint32_t> mipsGlobalPointerRVA;

  // IA-64 global pointer RVA (defined at StartOf(.srdata/.sdata) + 0x200000,
  // or by an explicit _gp symbol), _gp symbol (synthetic or user-defined
  // section symbol), and synthesized 8-byte .srdata pointer slots for
  // IMAGE_REL_IA64_LTOFF22 relocations.
  std::optional<uint32_t> ia64GlobalPointerRVA;
  Defined *ia64GpSym = nullptr;
  llvm::DenseMap<std::pair<Symbol *, int64_t>, Chunk *> ia64LtoffSlots;

  // PowerPC synthesized TOC slots for non-TOCDEFN TOCREL16/TOCREL14 relocs
  // and pre-indexed IMGLUE restore instructions for live sections.
  Chunk *ppcTocChunk = nullptr;
  llvm::DenseMap<Defined *, uint32_t> ppcTocOffsets;
  llvm::DenseMap<Symbol *, uint32_t> ppcImglueInsts;

  // True when an Alpha, MIPS, or PowerPC image contains NTUW unwind tables.
  bool ntuwImage = false;

  DynamicRelocsChunk *dynamicRelocs = nullptr;
};

} // namespace lld::coff

#endif
