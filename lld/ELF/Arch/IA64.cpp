//===- IA64.cpp -----------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Intel Itanium (IA-64) ELF64 psABI linker support:
// - 128-bit little-endian bundle unpacking/repacking and slot-encoded
//   relocations (r_offset & 3) with bundle-aligned PC adjustment.
// - Official Procedure Descriptors (.opd), short-data PLT descriptors
//   (.IA_64.pltoff), PLT0 / FULL_PLT (ld8.acq) / MIN_PLT stubs, and
//   DT_IA_64_PLT_RESERVE / DT_PLTGOT (= __gp).
// - Two-pass link-time relaxation: PCREL21B range-extension thunks (MLX brl),
//   PCREL60B (brl -> br in MBB) contraction, and LTOFF22X + LDXMOV -> GPREL22
//   + nop.m / (qp) adds r1 = 0, r3 (0x10800000000ULL).
// - Variant I TLS (tp = r13, 16-byte TCB) and sorted .IA_64.unwind tables.
//
//===----------------------------------------------------------------------===//

#include "InputFiles.h"
#include "OutputSections.h"
#include "RelocScan.h"
#include "SymbolTable.h"
#include "Symbols.h"
#include "SyntheticSections.h"
#include "Target.h"
#include "Thunks.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <cstdint>

using namespace llvm;
using namespace llvm::object;
using namespace llvm::support::endian;
using namespace llvm::ELF;
using namespace lld;
using namespace lld::elf;

namespace {

constexpr uint64_t kSlotMask = (1ULL << 41) - 1;
constexpr uint64_t kNopM = 0x00008000000ULL;
constexpr uint64_t kNopI = 0x00008000000ULL;
constexpr uint64_t kNopB = 0x04000000000ULL;

// Intel Itanium Architecture SDM Vol. 3 bundle pack/unpack helpers.
// Instruction bundles are always stored in little-endian byte order.
static void unpackBundle(const uint8_t *bundle, uint8_t &tmpl,
                         uint64_t slots[3]) {
  uint64_t lo64 = read64le(bundle);
  uint64_t hi64 = read64le(bundle + 8);
  tmpl = static_cast<uint8_t>(lo64 & 0x1FULL);
  slots[0] = (lo64 >> 5) & kSlotMask;
  slots[1] = ((lo64 >> 46) | ((hi64 & 0x7FFFFFULL) << 18)) & kSlotMask;
  slots[2] = (hi64 >> 23) & kSlotMask;
}

static void packBundle(uint8_t *bundle, uint8_t tmpl,
                       const uint64_t slots[3]) {
  uint64_t s0 = slots[0] & kSlotMask;
  uint64_t s1 = slots[1] & kSlotMask;
  uint64_t s2 = slots[2] & kSlotMask;
  uint64_t lo64 = (static_cast<uint64_t>(tmpl) & 0x1FULL) | (s0 << 5) |
                  ((s1 & 0x3FFFFULL) << 46);
  uint64_t hi64 = ((s1 >> 18) & 0x7FFFFFULL) | (s2 << 23);
  write64le(bundle, lo64);
  write64le(bundle + 8, hi64);
}

// Patch Format A4 signed 14-bit immediate (bits [36], [32:27], [19:13]).
static uint64_t patchImm14(uint64_t slot, uint64_t v) {
  constexpr uint64_t mask = (1ULL << 36) | (0x3FULL << 27) | (0x7FULL << 13);
  slot &= ~mask;
  slot |= ((v >> 13) & 0x1ULL) << 36;
  slot |= ((v >> 7) & 0x3FULL) << 27;
  slot |= (v & 0x7FULL) << 13;
  return slot & kSlotMask;
}

// Patch Format A5 signed 22-bit immediate (bits [36], [35:27], [26:22],
// [19:13]).
static uint64_t patchImm22(uint64_t slot, uint64_t v) {
  constexpr uint64_t mask =
      (1ULL << 36) | (0x1FFULL << 27) | (0x1FULL << 22) | (0x7FULL << 13);
  slot &= ~mask;
  slot |= ((v >> 21) & 0x1ULL) << 36;
  slot |= ((v >> 7) & 0x1FFULL) << 27;
  slot |= ((v >> 16) & 0x1FULL) << 22;
  slot |= (v & 0x7FULL) << 13;
  return slot & kSlotMask;
}

// Patch Format X2 movl 64-bit immediate across L-slot (s1) and X-slot (s2).
static void patchImm64(uint64_t &s1, uint64_t &s2, uint64_t v) {
  s1 = (v >> 22) & kSlotMask;
  constexpr uint64_t mask = (1ULL << 36) | (0x1FFULL << 27) | (0x1FULL << 22) |
                            (1ULL << 21) | (0x7FULL << 13);
  s2 &= ~mask;
  s2 |= ((v >> 63) & 0x1ULL) << 36;
  s2 |= ((v >> 7) & 0x1FFULL) << 27;
  s2 |= ((v >> 16) & 0x1FULL) << 22;
  s2 |= ((v >> 21) & 0x1ULL) << 21;
  s2 |= (v & 0x7FULL) << 13;
  s2 &= kSlotMask;
}

// Patch Format B1/B2/B3/B6 21-bit bundle displacement (bits [36], [32:13]).
static uint64_t patchPCRel21B(uint64_t slot, uint64_t d21) {
  constexpr uint64_t mask = (1ULL << 36) | (0xFFFFFULL << 13);
  slot &= ~mask;
  slot |= ((d21 >> 20) & 0x1ULL) << 36;
  slot |= (d21 & 0xFFFFFULL) << 13;
  return slot & kSlotMask;
}

// Patch Format M20/M21/I20 21-bit bundle displacement (bits [36], [32:20],
// [12:6]).
static uint64_t patchPCRel21M(uint64_t slot, uint64_t d21) {
  constexpr uint64_t mask = (1ULL << 36) | (0x1FFFULL << 20) | (0x7FULL << 6);
  slot &= ~mask;
  slot |= ((d21 >> 20) & 0x1ULL) << 36;
  slot |= ((d21 >> 7) & 0x1FFFULL) << 20;
  slot |= (d21 & 0x7FULL) << 6;
  return slot & kSlotMask;
}

// Patch Format F14 21-bit bundle displacement (bits [36], [25:6]).
static uint64_t patchPCRel21F(uint64_t slot, uint64_t d21) {
  constexpr uint64_t mask = (1ULL << 36) | (0xFFFFFULL << 6);
  slot &= ~mask;
  slot |= ((d21 >> 20) & 0x1ULL) << 36;
  slot |= (d21 & 0xFFFFFULL) << 6;
  return slot & kSlotMask;
}

// Patch Format X3/X4 brl 60-bit bundle displacement across L-slot (s1) and
// X-slot (s2). L[1:0] are ignored/zero.
static void patchPCRel60B(uint64_t &s1, uint64_t &s2, uint64_t d60) {
  s1 = ((d60 >> 20) & 0x7FFFFFFFFFULL) << 2;
  constexpr uint64_t mask = (1ULL << 36) | (0xFFFFFULL << 13);
  s2 &= ~mask;
  s2 |= ((d60 >> 59) & 0x1ULL) << 36;
  s2 |= (d60 & 0xFFFFFULL) << 13;
  s2 &= kSlotMask;
}

// 41-bit instruction builders for PLT stubs and range thunks
// (Intel Itanium Architecture SDM Vol. 3, Ch. 4).

// Format A5: addl r1 = imm22, r3 (r3 must be in r0..r3).
static uint64_t encodeAddl(uint64_t r1, uint64_t r3, int64_t imm22) {
  assert(r3 < 4 && "addl r3 must be r0..r3");
  uint64_t insn = (9ULL << 37) | ((r3 & 0x3ULL) << 20) | ((r1 & 0x7FULL) << 6);
  return patchImm22(insn, static_cast<uint64_t>(imm22));
}

// Format A4: adds r1 = 0, r3 (canonical `mov r1 = r3`).
static uint64_t encodeMovReg(uint64_t r1, uint64_t r3) {
  return 0x10800000000ULL | ((r3 & 0x7FULL) << 20) | ((r1 & 0x7FULL) << 6);
}

// Format M1: ld8 r1 = [r3] (op=4, x6=0x03, hint=0).
static uint64_t encodeLd8(uint64_t r1, uint64_t r3) {
  return (4ULL << 37) | (0x03ULL << 30) | ((r3 & 0x7FULL) << 20) |
         ((r1 & 0x7FULL) << 6);
}

// Format M3: ld8[.acq] r1 = [r3], imm9 (op=5, x6=0x03 or 0x17 for .acq).
static uint64_t encodeLd8PostInc(uint64_t r1, uint64_t r3, int64_t imm9,
                                 bool acq) {
  uint64_t x6 = acq ? 0x17ULL : 0x03ULL;
  uint64_t v = static_cast<uint64_t>(imm9);
  return (5ULL << 37) | (((v >> 8) & 0x1ULL) << 36) | (x6 << 30) |
         (((v >> 7) & 0x1ULL) << 27) | ((r3 & 0x7FULL) << 20) |
         ((v & 0x7FULL) << 13) | ((r1 & 0x7FULL) << 6);
}

// Format I21: mov b1 = r2 (op=0, x3=7, ih=0, x=0, wh=01, tag13=0).
static uint64_t encodeMovToBr(uint64_t b1, uint64_t r2) {
  return (7ULL << 33) | (1ULL << 20) | ((r2 & 0x7FULL) << 13) |
         ((b1 & 0x7ULL) << 6);
}

// Format B4: br.cond.sptk.many b2 (op=0, x6=0x20, btype=0, wh=0, p=1, d=0).
static uint64_t encodeBrCondInd(uint64_t b2) {
  return (0x20ULL << 27) | ((b2 & 0x7ULL) << 13) | (1ULL << 12);
}

// Format B1: br.cond.sptk.few target25 (op=4, btype=0, wh=0, p=0, d=0).
static uint64_t encodeBrCondDisp(int64_t byteDisp) {
  uint64_t d21 = static_cast<uint64_t>(byteDisp >> 4) & 0x1FFFFFULL;
  return patchPCRel21B(4ULL << 37, d21);
}

static bool isIA64ShortSection(const OutputSection *os) {
  if (!os || !(os->flags & SHF_ALLOC) || (os->flags & SHF_EXECINSTR) ||
      (os->flags & SHF_TLS))
    return false;
  return (os->flags & SHF_IA_64_SHORT) || os->name == ".got" ||
         os->name == ".got.plt" || os->name == ".IA_64.pltoff" ||
         os->name == ".srodata" || os->name == ".srdata" ||
         os->name == ".sdata" || os->name == ".sbss";
}

// Return true if references to sym's function descriptor must be resolved by
// the dynamic linker via R_IA_64_FPTR64LSB so canonical function pointer
// equality holds across modules (including STV_PROTECTED exports in a DSO).
static bool needsDynamicFptr(Ctx &ctx, const Symbol &sym) {
  if (sym.isPreemptible)
    return true;
  return ctx.arg.shared && sym.isExported && !sym.isUndefined();
}

// Return true if an LTOFF22X / LDXMOV pair targeting (sym + addend) can be
// relaxed to GP-relative addressing (GPREL22 + nop.m / mov).
static bool canRelaxLtoff22x(Ctx &ctx, const Symbol &sym, int64_t addend) {
  if (!ctx.arg.relax)
    return false;
  if (sym.isPreemptible || !sym.isDefined() || sym.isTls() || sym.isGnuIFunc())
    return false;
  if (isAbsolute(sym) && ctx.arg.isPic)
    return false;
  int64_t gpOff = static_cast<int64_t>(sym.getVA(ctx, addend) - getIA64Gp(ctx));
  return isInt<22>(gpOff);
}

class IA64 final : public TargetInfo {
public:
  explicit IA64(Ctx &);
  uint32_t calcEFlags() const override;
  void initTargetSpecificSections() override;
  RelExpr getRelExpr(RelType type, const Symbol &s,
                     const uint8_t *loc) const override;
  RelType getDynRel(RelType type) const override;
  template <class RelTy>
  void scanSectionImpl(InputSectionBase &sec, Relocs<RelTy> rels,
                       unsigned shard);
  void scanSection(InputSectionBase &sec, unsigned shard) override;
  void finalizeRelocScan() override;
  bool needsThunk(RelExpr expr, RelType type, const InputFile *file,
                  uint64_t branchAddr, const Symbol &s,
                  int64_t a) const override;
  uint32_t getThunkSectionSpacing() const override;
  bool inBranchRange(RelType type, uint64_t src, uint64_t dst) const override;
  void finalizeRelax(int passes) const override;
  void relocate(uint8_t *loc, const Relocation &rel,
                uint64_t val) const override;
  void writePltHeader(uint8_t *buf) const override;
  void writePlt(uint8_t *buf, const Symbol &sym,
                uint64_t pltEntryAddr) const override;
};

} // end anonymous namespace

//===----------------------------------------------------------------------===//
// IA64 Synthetic Sections (.got, .opd, .IA_64.pltoff)
//===----------------------------------------------------------------------===//

IA64GotSection::IA64GotSection(Ctx &ctx)
    : SyntheticSection(ctx, ".got", SHT_PROGBITS,
                       SHF_ALLOC | SHF_WRITE | SHF_IA_64_SHORT, 8) {}

std::pair<uint64_t, bool> IA64GotSection::addEntry(EntryKind kind, Symbol *sym,
                                                   int64_t addend) {
  Key key{{sym, addend}, static_cast<uint32_t>(kind)};
  auto [it, inserted] =
      entryMap.try_emplace(key, static_cast<uint32_t>(entries.size()));
  if (inserted)
    entries.push_back({kind, sym, addend});
  return {static_cast<uint64_t>(it->second) * 8, inserted};
}

uint64_t IA64GotSection::getEntryVA(EntryKind kind, const Symbol *sym,
                                    int64_t addend) const {
  Key key{{sym, addend}, static_cast<uint32_t>(kind)};
  auto it = entryMap.find(key);
  assert(it != entryMap.end() && "missing IA-64 GOT entry");
  return getVA() + static_cast<uint64_t>(it->second) * 8;
}

void IA64GotSection::writeTo(uint8_t *buf) {
  for (size_t i = 0, e = entries.size(); i != e; ++i) {
    const Entry &ent = entries[i];
    uint64_t val = 0;
    switch (ent.kind) {
    case Val:
      if (ent.sym && !ent.sym->isPreemptible)
        val = ent.sym->getVA(ctx, ent.addend);
      break;
    case Fptr:
      if (ent.sym && !needsDynamicFptr(ctx, *ent.sym) &&
          !ent.sym->isUndefined())
        val = ctx.in.ia64Opd->getEntryVA(*ent.sym, ent.addend);
      break;
    case TpRel:
      if (ent.sym && !ctx.arg.shared && !ent.sym->isPreemptible)
        val = getRelocTargetVA(
            ctx, Relocation{R_TPREL, R_IA_64_TPREL64LSB, 0, ent.addend, ent.sym},
            0);
      break;
    case DtpMod:
      if (!ctx.arg.shared && (!ent.sym || !ent.sym->isPreemptible))
        val = 1;
      break;
    case DtpRel:
      if (ent.sym && !ent.sym->isPreemptible)
        val = ent.sym->getVA(ctx, ent.addend);
      break;
    }
    write64le(buf + i * 8, val);
  }
}

IA64OpdSection::IA64OpdSection(Ctx &ctx)
    : SyntheticSection(ctx, ".opd", SHT_PROGBITS,
                       SHF_ALLOC | (ctx.arg.isPic ? SHF_WRITE : 0), 16) {}

std::pair<uint64_t, bool> IA64OpdSection::addEntry(Symbol &sym,
                                                   int64_t addend) {
  auto [it, inserted] = entryMap.try_emplace(
      {&sym, addend}, static_cast<uint32_t>(entries.size()));
  if (inserted)
    entries.push_back({&sym, addend});
  return {static_cast<uint64_t>(it->second) * 16, inserted};
}

uint64_t IA64OpdSection::getEntryVA(const Symbol &sym, int64_t addend) const {
  auto it = entryMap.find({&sym, addend});
  assert(it != entryMap.end() && "missing IA-64 .opd entry");
  return getVA() + static_cast<uint64_t>(it->second) * 16;
}

void IA64OpdSection::writeTo(uint8_t *buf) {
  uint64_t gp = getIA64Gp(ctx);
  for (size_t i = 0, e = entries.size(); i != e; ++i) {
    const Entry &ent = entries[i];
    write64le(buf + i * 16, ent.sym->getVA(ctx, ent.addend));
    write64le(buf + i * 16 + 8, gp);
  }
}

IA64PltOffSection::IA64PltOffSection(Ctx &ctx)
    : SyntheticSection(ctx, ".IA_64.pltoff", SHT_PROGBITS,
                       SHF_ALLOC | SHF_WRITE | SHF_IA_64_SHORT, 16) {}

uint64_t IA64PltOffSection::addPltEntry(Symbol &sym) {
  auto [it, inserted] =
      entryMap.try_emplace({&sym, 0}, static_cast<uint32_t>(entries.size()));
  if (inserted)
    entries.push_back({&sym, 0, /*isPlt=*/true});
  else
    entries[it->second].isPlt = true;
  return static_cast<uint64_t>(it->second) * 16;
}

std::pair<uint64_t, bool> IA64PltOffSection::addLocalEntry(Symbol &sym,
                                                           int64_t addend) {
  auto [it, inserted] = entryMap.try_emplace(
      {&sym, addend}, static_cast<uint32_t>(entries.size()));
  if (inserted)
    entries.push_back({&sym, addend, /*isPlt=*/false});
  return {static_cast<uint64_t>(it->second) * 16, inserted};
}

uint64_t IA64PltOffSection::getEntryVA(const Symbol &sym,
                                       int64_t addend) const {
  auto it = entryMap.find({&sym, addend});
  assert(it != entryMap.end() && "missing IA-64 .IA_64.pltoff entry");
  return getVA() + static_cast<uint64_t>(it->second) * 16;
}

void IA64PltOffSection::writeTo(uint8_t *buf) {
  uint64_t gp = getIA64Gp(ctx);
  for (size_t i = 0, e = entries.size(); i != e; ++i) {
    const Entry &ent = entries[i];
    if (!ent.isPlt && ent.sym->isUndefined() && !ent.sym->isPreemptible) {
      write64le(buf + i * 16, 0);
      write64le(buf + i * 16 + 8, 0);
      continue;
    }
    // For lazy-bound PLT entries, the initial descriptor points to MIN_PLT
    // (immediately following the 32-byte 2-bundle FULL_PLT entry).
    uint64_t entryIP =
        ent.isPlt ? (ent.sym->getPltVA(ctx) + 32)
                  : ent.sym->getVA(ctx, ent.addend);
    write64le(buf + i * 16, entryIP);
    write64le(buf + i * 16 + 8, gp);
  }
}

//===----------------------------------------------------------------------===//
// Global Helpers (GP, Unwind Sorting, Range-Extension Thunks)
//===----------------------------------------------------------------------===//

uint64_t elf::getIA64Gp(Ctx &ctx) {
  if (ctx.sym.ia64Gp)
    return ctx.sym.ia64Gp->getVA(ctx);
  if (Symbol *s = ctx.symtab->find("__gp"))
    if (s->isDefined())
      return s->getVA(ctx);
  if (ctx.in.ia64Got && ctx.in.ia64Got->getParent())
    return ctx.in.ia64Got->getVA();
  if (ctx.in.got && ctx.in.got->getParent())
    return ctx.in.got->getVA();
  return 0;
}

bool elf::updateIA64Gp(Ctx &ctx) {
  if (!ctx.sym.ia64Gp)
    return false;
  OutputSection *firstShort = nullptr;
  OutputSection *fallbackWrite = nullptr;
  uint64_t minShort = UINT64_MAX;
  uint64_t maxShort = 0;
  for (OutputSection *os : ctx.outputSections) {
    if (!(os->flags & SHF_ALLOC))
      continue;
    if (!fallbackWrite && (os->flags & SHF_WRITE) &&
        !(os->flags & SHF_EXECINSTR))
      fallbackWrite = os;
    if (os->name == ".data")
      fallbackWrite = os;
    if (!isIA64ShortSection(os))
      continue;
    if (!firstShort)
      firstShort = os;
    if (os->size > 0) {
      minShort = std::min(minShort, os->addr);
      maxShort = std::max(maxShort, os->addr + os->size);
    }
  }
  SectionBase *oldSec = ctx.sym.ia64Gp->section;
  uint64_t oldVal = ctx.sym.ia64Gp->value;
  if (firstShort) {
    ctx.sym.ia64Gp->section = firstShort;
    if (minShort < maxShort) {
      uint64_t span = maxShort - minShort;
      uint64_t gpOff =
          std::min<uint64_t>(0x200000ULL, alignTo((span + 1) / 2, 16));
      ctx.sym.ia64Gp->value = (minShort - firstShort->addr) + gpOff;
    } else {
      ctx.sym.ia64Gp->value = 0;
    }
  } else if (fallbackWrite) {
    ctx.sym.ia64Gp->section = fallbackWrite;
    ctx.sym.ia64Gp->value = 0;
  }
  return oldSec != ctx.sym.ia64Gp->section || oldVal != ctx.sym.ia64Gp->value;
}

void elf::sortIA64UnwindTable(uint8_t *buf, size_t size) {
  if (size < 48 || (size % 24) != 0)
    return;
  struct UnwindEntry {
    uint8_t bytes[24];
  };
  static_assert(sizeof(UnwindEntry) == 24, "IA-64 unwind entry must be 24B");
  MutableArrayRef<UnwindEntry> entries(reinterpret_cast<UnwindEntry *>(buf),
                                       size / 24);
  llvm::stable_sort(entries, [](const UnwindEntry &a, const UnwindEntry &b) {
    uint64_t aStart = read64le(a.bytes);
    uint64_t bStart = read64le(b.bytes);
    if (aStart != bStart)
      return aStart < bStart;
    return read64le(a.bytes + 8) < read64le(b.bytes + 8);
  });
}

void elf::writeIA64LongBranchThunk(Ctx &ctx, uint8_t *buf, uint64_t p,
                                   uint64_t s) {
  int64_t disp = static_cast<int64_t>(s - p);
  if (disp & 0xF)
    Err(ctx) << "IA-64 long branch thunk target is not 16-byte aligned";
  uint64_t d60 = static_cast<uint64_t>(disp >> 4) & ((1ULL << 60) - 1);
  // Single 16-byte MLX bundle (template 0x05 = .mlx with end stop):
  //   { .mlx nop.m 0; brl.cond.sptk.many target ;; }
  uint64_t slots[3] = {kNopM, 0, (0xCULL << 37) | (1ULL << 12)};
  patchPCRel60B(slots[1], slots[2], d60);
  packBundle(buf, 0x05, slots);
}

//===----------------------------------------------------------------------===//
// IA64 TargetInfo Implementation
//===----------------------------------------------------------------------===//

IA64::IA64(Ctx &ctx) : TargetInfo(ctx) {
  copyRel = R_IA_64_COPY;
  gotRel = R_IA_64_DIR64LSB;
  pltRel = R_IA_64_IPLTLSB;
  relativeRel = R_IA_64_REL64LSB;
  symbolicRel = R_IA_64_DIR64LSB;
  tlsGotRel = R_IA_64_TPREL64LSB;
  tlsModuleIndexRel = R_IA_64_DTPMOD64LSB;
  tlsOffsetRel = R_IA_64_DTPREL64LSB;

  gotEntrySize = 8;
  gotPltHeaderEntriesNum = 3;
  // PLT0 is 3 bundles (48 bytes); each PLT entry is FULL_PLT (2 bundles) +
  // MIN_PLT (1 bundle) = 3 bundles (48 bytes).
  pltHeaderSize = 48;
  pltEntrySize = 48;

  defaultImageBase = 0x400000;
  defaultCommonPageSize = 0x4000;
  defaultMaxPageSize = 0x10000;
  needsThunks = true;
  // Zeroed bytes decode as template 0x00 with break.m 0 / break.i 0 / break.i 0.
  trapInstr = {0x00, 0x00, 0x00, 0x00};
}

uint32_t IA64::calcEFlags() const {
  uint32_t flags = 0;
  for (InputFile *f : ctx.objectFiles)
    flags |= cast<ObjFile<ELF64LE>>(f)->getObj().getHeader().e_flags;
  flags |= EF_IA_64_ABI64;
  return flags;
}

void IA64::initTargetSpecificSections() {
  ctx.in.ia64Opd = std::make_unique<IA64OpdSection>(ctx);
  ctx.inputSections.push_back(ctx.in.ia64Opd.get());
  ctx.in.ia64PltOff = std::make_unique<IA64PltOffSection>(ctx);
  ctx.inputSections.push_back(ctx.in.ia64PltOff.get());
}

RelExpr IA64::getRelExpr(RelType type, const Symbol &s,
                         const uint8_t *loc) const {
  switch (type) {
  case R_IA_64_NONE:
    return R_NONE;
  case R_IA_64_IMM14:
  case R_IA_64_IMM22:
  case R_IA_64_IMM64:
  case R_IA_64_DIR32LSB:
  case R_IA_64_DIR64LSB:
  case R_IA_64_REL32LSB:
  case R_IA_64_REL64LSB:
  case R_IA_64_LTV32LSB:
  case R_IA_64_LTV64LSB:
  case R_IA_64_IPLTLSB:
  case R_IA_64_DTPMOD64LSB:
    return R_ABS;
  case R_IA_64_GPREL22:
  case R_IA_64_GPREL64I:
  case R_IA_64_GPREL32LSB:
  case R_IA_64_GPREL64LSB:
    return RE_IA64_GPREL;
  case R_IA_64_LTOFF22:
  case R_IA_64_LTOFF22X:
  case R_IA_64_LTOFF64I:
    return RE_IA64_LTOFF;
  case R_IA_64_LDXMOV:
    return RE_IA64_LDXMOV;
  case R_IA_64_PLTOFF22:
  case R_IA_64_PLTOFF64I:
  case R_IA_64_PLTOFF64LSB:
    return RE_IA64_PLTOFF;
  case R_IA_64_FPTR32LSB:
  case R_IA_64_FPTR64LSB:
  case R_IA_64_FPTR64I:
    return RE_IA64_FPTR;
  case R_IA_64_LTOFF_FPTR22:
  case R_IA_64_LTOFF_FPTR64I:
  case R_IA_64_LTOFF_FPTR32LSB:
  case R_IA_64_LTOFF_FPTR64LSB:
    return RE_IA64_LTOFF_FPTR;
  case R_IA_64_PCREL21B:
  case R_IA_64_PCREL60B:
    return R_PLT_PC;
  case R_IA_64_PCREL21BI:
  case R_IA_64_PCREL21M:
  case R_IA_64_PCREL21F:
  case R_IA_64_PCREL22:
  case R_IA_64_PCREL64I:
  case R_IA_64_PCREL32LSB:
  case R_IA_64_PCREL64LSB:
    return R_PC;
  case R_IA_64_SEGREL32LSB:
  case R_IA_64_SEGREL64LSB:
    return RE_IA64_SEGREL;
  case R_IA_64_SECREL32LSB:
  case R_IA_64_SECREL64LSB:
    return RE_IA64_SECREL;
  case R_IA_64_TPREL14:
  case R_IA_64_TPREL22:
  case R_IA_64_TPREL64I:
  case R_IA_64_TPREL64LSB:
    return R_TPREL;
  case R_IA_64_LTOFF_TPREL22:
    return RE_IA64_LTOFF_TPREL;
  case R_IA_64_LTOFF_DTPMOD22:
    return RE_IA64_LTOFF_DTPMOD;
  case R_IA_64_DTPREL14:
  case R_IA_64_DTPREL22:
  case R_IA_64_DTPREL64I:
  case R_IA_64_DTPREL32LSB:
  case R_IA_64_DTPREL64LSB:
    return R_DTPREL;
  case R_IA_64_LTOFF_DTPREL22:
    return RE_IA64_LTOFF_DTPREL;
  default:
    Err(ctx) << getErrorLoc(ctx, loc) << "unknown IA-64 relocation (" << type.v
             << ") against symbol " << &s;
    return R_NONE;
  }
}

RelType IA64::getDynRel(RelType type) const {
  switch (type) {
  case R_IA_64_DIR64LSB:
  case R_IA_64_FPTR32LSB:
  case R_IA_64_FPTR64LSB:
  case R_IA_64_IPLTLSB:
  case R_IA_64_TPREL64LSB:
  case R_IA_64_DTPMOD64LSB:
  case R_IA_64_DTPREL64LSB:
    return type;
  default:
    return R_IA_64_NONE;
  }
}

template <class RelTy>
void IA64::scanSectionImpl(InputSectionBase &sec, Relocs<RelTy> rels,
                           unsigned shard) {
  RelocScan rs(ctx, &sec, shard);
  sec.relocations.reserve(rels.size());
  const bool canWrite = (sec.flags & SHF_WRITE) || !ctx.arg.zText;

  for (const RelTy &rel : rels) {
    RelType type = rel.getType(false);
    if (type == R_IA_64_NONE)
      continue;
    uint32_t symIdx = rel.getSymbol(false);
    Symbol &sym = sec.file->getSymbol(symIdx);
    uint64_t offset = rel.r_offset;
    if (sym.isUndefined() && symIdx != 0 &&
        rs.maybeReportUndefined(cast<Undefined>(sym), offset))
      continue;
    if (sym.isGnuIFunc()) {
      Err(ctx) << sec.getLocation(offset)
               << ": STT_GNU_IFUNC symbols are not supported on IA-64";
      continue;
    }
    int64_t addend = rs.getAddend(rel, type);

    switch (type) {
    case R_IA_64_IMM14:
    case R_IA_64_IMM22:
    case R_IA_64_IMM64:
    case R_IA_64_DIR32LSB:
    case R_IA_64_DIR64LSB:
    case R_IA_64_REL32LSB:
    case R_IA_64_REL64LSB:
      rs.process(R_ABS, type, offset, sym, addend);
      break;
    case R_IA_64_LTV32LSB:
    case R_IA_64_LTV64LSB:
      // Link-time virtual address: never produces a dynamic relocation.
      sec.addReloc({R_ABS, type, offset, addend, &sym});
      break;
    case R_IA_64_GPREL22:
    case R_IA_64_GPREL64I:
    case R_IA_64_GPREL32LSB:
    case R_IA_64_GPREL64LSB:
      rs.process(RE_IA64_GPREL, type, offset, sym, addend);
      break;
    case R_IA_64_LTOFF22:
    case R_IA_64_LTOFF22X:
    case R_IA_64_LTOFF64I:
      sec.addReloc({RE_IA64_LTOFF, type, offset, addend, &sym});
      break;
    case R_IA_64_LDXMOV:
      // Default to no-op (R_RELAX_HINT); finalizeRelax() upgrades eligible
      // sites to RE_IA64_LDXMOV when the paired LTOFF22X relaxes to GPREL22.
      sec.addReloc({R_RELAX_HINT, type, offset, addend, &sym});
      break;
    case R_IA_64_PLTOFF22:
    case R_IA_64_PLTOFF64I:
    case R_IA_64_PLTOFF64LSB:
      if (sym.isPreemptible && addend == 0)
        sym.setFlags(NEEDS_PLT);
      sec.addReloc({RE_IA64_PLTOFF, type, offset, addend, &sym});
      break;
    case R_IA_64_FPTR32LSB:
    case R_IA_64_FPTR64LSB:
    case R_IA_64_FPTR64I:
      if (needsDynamicFptr(ctx, sym)) {
        if (canWrite &&
            (type == R_IA_64_FPTR64LSB || type == R_IA_64_FPTR32LSB)) {
          ctx.in.relaDyn->addReloc<true>(
              {type, &sec, offset, /*isAgainstSymbol=*/true, sym, addend,
               R_ADDEND},
              shard);
        } else {
          Err(ctx) << sec.getLocation(offset) << ": relocation " << type
                   << " cannot be used against symbol '" << &sym
                   << "'; recompile with -fPIC";
        }
      } else if (sym.isUndefined()) {
        sec.addReloc({R_ADDEND, type, offset, 0, &sym});
      } else if (ctx.arg.isPic) {
        if (canWrite && type == R_IA_64_FPTR64LSB) {
          // Allocate .opd entry and emit R_IA_64_REL64LSB in finalizeRelocScan.
          sec.addReloc({RE_IA64_FPTR, type, offset, addend, &sym});
        } else {
          Err(ctx) << sec.getLocation(offset) << ": relocation " << type
                   << " cannot be used against symbol '" << &sym
                   << "'; recompile with -fPIC";
        }
      } else {
        sec.addReloc({RE_IA64_FPTR, type, offset, addend, &sym});
      }
      break;
    case R_IA_64_LTOFF_FPTR22:
    case R_IA_64_LTOFF_FPTR64I:
    case R_IA_64_LTOFF_FPTR32LSB:
    case R_IA_64_LTOFF_FPTR64LSB:
      sec.addReloc({RE_IA64_LTOFF_FPTR, type, offset, addend, &sym});
      break;
    case R_IA_64_PCREL21B:
    case R_IA_64_PCREL60B:
      rs.processR_PLT_PC(type, offset, addend, sym);
      break;
    case R_IA_64_PCREL21BI:
    case R_IA_64_PCREL21M:
    case R_IA_64_PCREL21F:
    case R_IA_64_PCREL22:
    case R_IA_64_PCREL64I:
    case R_IA_64_PCREL32LSB:
    case R_IA_64_PCREL64LSB:
      rs.processR_PC(type, offset, addend, sym);
      break;
    case R_IA_64_SEGREL32LSB:
    case R_IA_64_SEGREL64LSB:
      sec.addReloc({RE_IA64_SEGREL, type, offset, addend, &sym});
      break;
    case R_IA_64_SECREL32LSB:
    case R_IA_64_SECREL64LSB:
      sec.addReloc({RE_IA64_SECREL, type, offset, addend, &sym});
      break;
    case R_IA_64_IPLTLSB:
      if (sym.isPreemptible) {
        if (canWrite)
          ctx.in.relaDyn->addReloc<true>(
              {R_IA_64_IPLTLSB, &sec, offset, /*isAgainstSymbol=*/true, sym,
               addend, R_ADDEND},
              shard);
        else
          Err(ctx) << sec.getLocation(offset) << ": relocation " << type
                   << " cannot be used against preemptible symbol '" << &sym
                   << "'; recompile with -fPIC";
      } else if (sym.isUndefined()) {
        // Non-preemptible undefined weak symbol: leave {0, 0} with no dynamic
        // relocation.
        break;
      } else if (ctx.arg.isPic) {
        if (!canWrite) {
          Err(ctx) << sec.getLocation(offset) << ": relocation " << type
                   << " cannot be used against local symbol; recompile with "
                      "-fPIC";
        } else if (isAbsolute(sym)) {
          // Absolute entry IP must not be shifted by load base; relocate only
          // the GP slot (+8) dynamically.
          sec.addReloc({R_ABS, R_IA_64_DIR64LSB, offset, addend, &sym});
          ctx.in.relaDyn->addReloc<true>(
              {R_IA_64_REL64LSB, &sec, offset + 8, /*isAgainstSymbol=*/false,
               *ctx.dummySym, 0, RE_IA64_GP},
              shard);
        } else {
          ctx.in.relaDyn->addReloc<true>(
              {R_IA_64_IPLTLSB, &sec, offset, /*isAgainstSymbol=*/false, sym,
               addend, R_ABS},
              shard);
        }
      } else {
        sec.addReloc({R_ABS, type, offset, addend, &sym});
      }
      break;
    case R_IA_64_TPREL14:
    case R_IA_64_TPREL22:
    case R_IA_64_TPREL64I:
      if (rs.checkTlsLe(offset, sym, type))
        continue;
      sec.addReloc({R_TPREL, type, offset, addend, &sym});
      break;
    case R_IA_64_TPREL64LSB:
      if (!ctx.arg.shared && !sym.isPreemptible) {
        sec.addReloc({R_TPREL, type, offset, addend, &sym});
      } else if (!canWrite) {
        Err(ctx) << sec.getLocation(offset) << ": relocation " << type
                 << " cannot be used against "
                 << (sym.isPreemptible ? "preemptible " : "local ")
                 << "symbol; recompile with -fPIC";
      } else {
        ctx.hasTlsIe.store(true, std::memory_order_relaxed);
        if (sym.isPreemptible)
          ctx.in.relaDyn->addReloc<true>(
              {R_IA_64_TPREL64LSB, &sec, offset, /*isAgainstSymbol=*/true, sym,
               addend, R_ADDEND},
              shard);
        else
          ctx.in.relaDyn->addReloc<true>(
              {R_IA_64_TPREL64LSB, &sec, offset, /*isAgainstSymbol=*/false, sym,
               addend, R_ABS},
              shard);
      }
      break;
    case R_IA_64_LTOFF_TPREL22:
      sec.addReloc({RE_IA64_LTOFF_TPREL, type, offset, addend, &sym});
      break;
    case R_IA_64_DTPMOD64LSB:
      if (!ctx.arg.shared && !sym.isPreemptible) {
        sec.addReloc({R_ADDEND, type, offset, 1, &sym});
      } else if (!canWrite) {
        Err(ctx) << sec.getLocation(offset) << ": relocation " << type
                 << " cannot be used against "
                 << (sym.isPreemptible ? "preemptible " : "local ")
                 << "symbol; recompile with -fPIC";
      } else if (sym.isPreemptible) {
        ctx.in.relaDyn->addReloc<true>(
            {R_IA_64_DTPMOD64LSB, &sec, offset, /*isAgainstSymbol=*/true, sym,
             0, R_ADDEND},
            shard);
      } else {
        ctx.in.relaDyn->addReloc<true>({R_IA_64_DTPMOD64LSB, &sec, offset},
                                       shard);
      }
      break;
    case R_IA_64_LTOFF_DTPMOD22:
      sec.addReloc({RE_IA64_LTOFF_DTPMOD, type, offset, 0, &sym});
      break;
    case R_IA_64_DTPREL14:
    case R_IA_64_DTPREL22:
    case R_IA_64_DTPREL64I:
    case R_IA_64_DTPREL32LSB:
      sec.addReloc({R_DTPREL, type, offset, addend, &sym});
      break;
    case R_IA_64_DTPREL64LSB:
      if (!sym.isPreemptible) {
        sec.addReloc({R_DTPREL, type, offset, addend, &sym});
      } else if (!canWrite) {
        Err(ctx) << sec.getLocation(offset) << ": relocation " << type
                 << " cannot be used against preemptible symbol '" << &sym
                 << "'; recompile with -fPIC";
      } else {
        ctx.in.relaDyn->addReloc<true>(
            {R_IA_64_DTPREL64LSB, &sec, offset, /*isAgainstSymbol=*/true, sym,
             addend, R_ADDEND},
            shard);
      }
      break;
    case R_IA_64_LTOFF_DTPREL22:
      sec.addReloc({RE_IA64_LTOFF_DTPREL, type, offset, addend, &sym});
      break;
    default:
      Err(ctx) << sec.getLocation(offset) << ": unknown IA-64 relocation ("
               << type.v << ") against symbol " << &sym;
      break;
    }
  }
}

void IA64::scanSection(InputSectionBase &sec, unsigned shard) {
  elf::scanSection1<ELF64LE>(*this, sec, shard);
}

// Deterministically populate .opd, .IA_64.pltoff, and .got entries and emit
// their dynamic relocations single-threaded after parallel scanRelocations().
void IA64::finalizeRelocScan() {
  IA64GotSection &got = *ctx.in.ia64Got;
  IA64OpdSection &opd = *ctx.in.ia64Opd;
  IA64PltOffSection &pltOff = *ctx.in.ia64PltOff;

  auto ensureOpd = [&](Symbol &sym, int64_t addend) {
    auto [opdOff, inserted] = opd.addEntry(sym, addend);
    if (inserted && ctx.arg.isPic) {
      if (!isAbsolute(sym))
        ctx.in.relaDyn->addReloc(
            {R_IA_64_REL64LSB, &opd, opdOff, false, sym, addend, R_ABS});
      ctx.in.relaDyn->addReloc({R_IA_64_REL64LSB, &opd, opdOff + 8, false,
                                *ctx.dummySym, 0, RE_IA64_GP});
    }
  };

  auto processSec = [&](InputSectionBase &sec) {
    for (const Relocation &rel : sec.relocs()) {
      Symbol &sym = *rel.sym;
      switch (rel.expr) {
      case RE_IA64_LTOFF: {
        auto [off, inserted] =
            got.addEntry(IA64GotSection::Val, &sym, rel.addend);
        if (!inserted)
          break;
        if (sym.isPreemptible)
          ctx.in.relaDyn->addReloc(
              {R_IA_64_DIR64LSB, &got, off, true, sym, rel.addend, R_ADDEND});
        else if (ctx.arg.isPic && !sym.isUndefined() && !isAbsolute(sym))
          ctx.in.relaDyn->addReloc(
              {R_IA_64_REL64LSB, &got, off, false, sym, rel.addend, R_ABS});
        break;
      }
      case RE_IA64_FPTR: {
        if (!needsDynamicFptr(ctx, sym) && !sym.isUndefined()) {
          ensureOpd(sym, rel.addend);
          if (ctx.arg.isPic && rel.type == R_IA_64_FPTR64LSB)
            ctx.in.relaDyn->addReloc({R_IA_64_REL64LSB, &sec, rel.offset, false,
                                      sym, rel.addend, RE_IA64_FPTR});
        }
        break;
      }
      case RE_IA64_LTOFF_FPTR: {
        auto [off, inserted] =
            got.addEntry(IA64GotSection::Fptr, &sym, rel.addend);
        if (!inserted)
          break;
        if (needsDynamicFptr(ctx, sym)) {
          ctx.in.relaDyn->addReloc({R_IA_64_FPTR64LSB, &got, off, true, sym,
                                    rel.addend, R_ADDEND});
        } else if (!sym.isUndefined()) {
          ensureOpd(sym, rel.addend);
          if (ctx.arg.isPic)
            ctx.in.relaDyn->addReloc({R_IA_64_REL64LSB, &got, off, false, sym,
                                      rel.addend, RE_IA64_FPTR});
        }
        break;
      }
      case RE_IA64_PLTOFF: {
        // Preemptible symbols with addend == 0 are added via addPltEntry() in
        // postScanRelocations() so they share the PLT's .IA_64.pltoff slot.
        if (sym.isPreemptible && rel.addend == 0)
          break;
        auto [off, inserted] = pltOff.addLocalEntry(sym, rel.addend);
        if (!inserted)
          break;
        if (sym.isPreemptible) {
          ctx.in.relaDyn->addReloc({R_IA_64_IPLTLSB, &pltOff, off, true, sym,
                                    rel.addend, R_ADDEND});
        } else if (ctx.arg.isPic && !sym.isUndefined()) {
          if (!isAbsolute(sym))
            ctx.in.relaDyn->addReloc(
                {R_IA_64_REL64LSB, &pltOff, off, false, sym, rel.addend,
                 R_ABS});
          ctx.in.relaDyn->addReloc({R_IA_64_REL64LSB, &pltOff, off + 8, false,
                                    *ctx.dummySym, 0, RE_IA64_GP});
        }
        break;
      }
      case RE_IA64_LTOFF_TPREL: {
        auto [off, inserted] =
            got.addEntry(IA64GotSection::TpRel, &sym, rel.addend);
        if (!inserted)
          break;
        if (ctx.arg.shared || sym.isPreemptible) {
          ctx.hasTlsIe.store(true, std::memory_order_relaxed);
          if (sym.isPreemptible)
            ctx.in.relaDyn->addReloc({R_IA_64_TPREL64LSB, &got, off, true, sym,
                                      rel.addend, R_ADDEND});
          else
            ctx.in.relaDyn->addReloc({R_IA_64_TPREL64LSB, &got, off, false, sym,
                                      rel.addend, R_ABS});
        }
        break;
      }
      case RE_IA64_LTOFF_DTPMOD: {
        Symbol *keySym = sym.isPreemptible ? &sym : nullptr;
        auto [off, inserted] = got.addEntry(IA64GotSection::DtpMod, keySym, 0);
        if (!inserted)
          break;
        if (sym.isPreemptible)
          ctx.in.relaDyn->addReloc(
              {R_IA_64_DTPMOD64LSB, &got, off, true, sym, 0, R_ADDEND});
        else if (ctx.arg.shared)
          ctx.in.relaDyn->addReloc({R_IA_64_DTPMOD64LSB, &got, off});
        break;
      }
      case RE_IA64_LTOFF_DTPREL: {
        auto [off, inserted] =
            got.addEntry(IA64GotSection::DtpRel, &sym, rel.addend);
        if (!inserted)
          break;
        if (sym.isPreemptible)
          ctx.in.relaDyn->addReloc({R_IA_64_DTPREL64LSB, &got, off, true, sym,
                                    rel.addend, R_ADDEND});
        break;
      }
      default:
        break;
      }
    }
  };

  for (ELFFileBase *file : ctx.objectFiles)
    for (InputSectionBase *s : file->getSections())
      if (s && s->kind() == SectionBase::Regular && s->isLive() &&
          (s->flags & SHF_ALLOC))
        processSec(*s);
  if (ctx.in.ehFrame)
    for (EhInputSection *s : ctx.in.ehFrame->sections)
      processSec(*s);
}

bool IA64::needsThunk(RelExpr expr, RelType type, const InputFile *file,
                      uint64_t branchAddr, const Symbol &s, int64_t a) const {
  if (type != R_IA_64_PCREL21B && type != R_IA_64_PCREL21BI &&
      type != R_IA_64_PCREL21M && type != R_IA_64_PCREL21F)
    return false;
  if (s.isUndefined() && !s.isInPlt(ctx))
    return false;
  uint64_t dst = (expr == R_PLT_PC && s.isInPlt(ctx)) ? s.getPltVA(ctx)
                                                       : s.getVA(ctx, a);
  return !inBranchRange(type, branchAddr, dst);
}

uint32_t IA64::getThunkSectionSpacing() const {
  // PCREL21B covers signed 25-bit byte displacements ([-16 MiB, +16 MiB)).
  // Reserve 256 KiB headroom for thunk section growth and alignment padding.
  return 0x1000000 - 0x40000;
}

bool IA64::inBranchRange(RelType type, uint64_t src, uint64_t dst) const {
  switch (type) {
  case R_IA_64_PCREL21B:
  case R_IA_64_PCREL21BI:
  case R_IA_64_PCREL21M:
  case R_IA_64_PCREL21F: {
    int64_t disp = static_cast<int64_t>(dst - (src & ~3ULL));
    return isInt<25>(disp);
  }
  case R_IA_64_PCREL60B:
    return true;
  default:
    return true;
  }
}

// Pass 1 link-time relaxation (runs once Pass 0 thunk creation, __gp centering,
// and section address assignment have converged):
// Relax eligible R_IA_64_LTOFF22X -> R_IA_64_GPREL22 and mark paired
// R_IA_64_LDXMOV sites (setting type = R_IA_64_NONE for --emit-relocs and
// expr = RE_IA64_LDXMOV for in-place rewrite during relocate()).
void IA64::finalizeRelax(int /*passes*/) const {
  if (!ctx.arg.relax)
    return;
  SmallVector<InputSection *, 0> storage;
  for (OutputSection *osec : ctx.outputSections) {
    if (!(osec->flags & SHF_ALLOC))
      continue;
    for (InputSection *sec : getInputSections(*osec, storage)) {
      for (Relocation &rel : sec->relocs()) {
        if (rel.type == R_IA_64_LTOFF22X &&
            canRelaxLtoff22x(ctx, *rel.sym, rel.addend)) {
          rel.type = R_IA_64_GPREL22;
          rel.expr = RE_IA64_GPREL;
        } else if (rel.type == R_IA_64_LDXMOV &&
                   canRelaxLtoff22x(ctx, *rel.sym, rel.addend)) {
          rel.type = R_IA_64_NONE;
          rel.expr = RE_IA64_LDXMOV;
        }
      }
    }
  }
}

void IA64::relocate(uint8_t *loc, const Relocation &rel, uint64_t val) const {
  // Handle relaxed LDXMOV sites first (rel.type was set to R_IA_64_NONE for
  // --emit-relocs consistency while rel.expr == RE_IA64_LDXMOV).
  if (rel.expr == RE_IA64_LDXMOV) {
    unsigned slot = rel.offset & 3U;
    if (slot > 2U) {
      Err(ctx) << getErrorLoc(ctx, loc) << "invalid IA-64 bundle slot index 3";
      return;
    }
    uint8_t *bundle = loc - slot;
    uint8_t tmpl = 0;
    uint64_t slots[3] = {0, 0, 0};
    unpackBundle(bundle, tmpl, slots);
    // Relaxed ld8.mov r1 = [r3] rewrite (Intel IA-64 psABI erratum: use
    // 0x10800000000ULL for major_op=8, x2a=2 `adds r1 = 0, r3`, NEVER
    // 0x8000000000ULL!).
    uint64_t insn = slots[slot];
    uint64_t r1 = (insn >> 6) & 0x7FULL;
    uint64_t r3 = (insn >> 20) & 0x7FULL;
    if (r1 == r3)
      slots[slot] = kNopM;
    else
      slots[slot] = (insn & 0x7F01FFFULL) | 0x10800000000ULL;
    packBundle(bundle, tmpl, slots);
    return;
  }

  // Data relocations (byte-addressed; no bundle slot encoding).
  switch (rel.type) {
  case R_IA_64_NONE:
    return;
  case R_IA_64_DIR32LSB:
  case R_IA_64_REL32LSB:
  case R_IA_64_LTV32LSB:
  case R_IA_64_FPTR32LSB:
  case R_IA_64_SEGREL32LSB:
  case R_IA_64_SECREL32LSB:
  case R_IA_64_DTPREL32LSB:
    checkIntUInt(ctx, loc, val, 32, rel);
    write32le(loc, val);
    return;
  case R_IA_64_GPREL32LSB:
  case R_IA_64_PCREL32LSB:
  case R_IA_64_LTOFF_FPTR32LSB:
    checkInt(ctx, loc, val, 32, rel);
    write32le(loc, val);
    return;
  case R_IA_64_DIR64LSB:
  case R_IA_64_REL64LSB:
  case R_IA_64_LTV64LSB:
  case R_IA_64_GPREL64LSB:
  case R_IA_64_PLTOFF64LSB:
  case R_IA_64_FPTR64LSB:
  case R_IA_64_LTOFF_FPTR64LSB:
  case R_IA_64_PCREL64LSB:
  case R_IA_64_SEGREL64LSB:
  case R_IA_64_SECREL64LSB:
  case R_IA_64_TPREL64LSB:
  case R_IA_64_DTPMOD64LSB:
  case R_IA_64_DTPREL64LSB:
    write64le(loc, val);
    return;
  case R_IA_64_IPLTLSB:
    write64le(loc, val);
    write64le(loc + 8, getIA64Gp(ctx));
    return;
  default:
    break;
  }

  // Instruction relocations encode the slot index (0, 1, or 2) in the low 2
  // bits of r_offset. Masking off the slot recovers the 16-byte bundle base.
  unsigned slot = rel.offset & 3U;
  if (slot > 2U) {
    Err(ctx) << getErrorLoc(ctx, loc) << "invalid IA-64 bundle slot index 3";
    return;
  }
  uint8_t *bundle = loc - slot;
  uint8_t tmpl = 0;
  uint64_t slots[3] = {0, 0, 0};
  unpackBundle(bundle, tmpl, slots);

  switch (rel.type) {
  case R_IA_64_IMM14:
  case R_IA_64_TPREL14:
  case R_IA_64_DTPREL14:
    checkInt(ctx, loc, val, 14, rel);
    slots[slot] = patchImm14(slots[slot], val);
    break;
  case R_IA_64_IMM22:
  case R_IA_64_GPREL22:
  case R_IA_64_LTOFF22:
  case R_IA_64_LTOFF22X:
  case R_IA_64_PLTOFF22:
  case R_IA_64_LTOFF_FPTR22:
  case R_IA_64_TPREL22:
  case R_IA_64_LTOFF_TPREL22:
  case R_IA_64_LTOFF_DTPMOD22:
  case R_IA_64_DTPREL22:
  case R_IA_64_LTOFF_DTPREL22:
    checkInt(ctx, loc, val, 22, rel);
    slots[slot] = patchImm22(slots[slot], val);
    break;
  case R_IA_64_PCREL22: {
    // TargetInfo::relocateAlloc computed S + A - (secAddr + rel.offset); add
    // back slot to obtain the bundle-relative displacement S + A - BundlePC.
    int64_t disp = static_cast<int64_t>(val) + static_cast<int64_t>(slot);
    checkInt(ctx, loc, disp, 22, rel);
    slots[slot] = patchImm22(slots[slot], static_cast<uint64_t>(disp));
    break;
  }
  case R_IA_64_IMM64:
  case R_IA_64_GPREL64I:
  case R_IA_64_LTOFF64I:
  case R_IA_64_PLTOFF64I:
  case R_IA_64_FPTR64I:
  case R_IA_64_LTOFF_FPTR64I:
  case R_IA_64_TPREL64I:
  case R_IA_64_DTPREL64I:
    // Both Linux (slot 1) and HP-UX (slot 2) offsets unpack the same MLX
    // bundle via bundle = loc - slot and patch slots[1] + slots[2].
    patchImm64(slots[1], slots[2], val);
    break;
  case R_IA_64_PCREL64I: {
    int64_t disp = static_cast<int64_t>(val) + static_cast<int64_t>(slot);
    patchImm64(slots[1], slots[2], static_cast<uint64_t>(disp));
    break;
  }
  case R_IA_64_PCREL21B:
  case R_IA_64_PCREL21BI:
  case R_IA_64_PCREL21M:
  case R_IA_64_PCREL21F: {
    int64_t disp = static_cast<int64_t>(val) + static_cast<int64_t>(slot);
    checkAlignment(ctx, loc, static_cast<uint64_t>(disp), 16, rel);
    checkInt(ctx, loc, disp, 25, rel);
    uint64_t d21 = static_cast<uint64_t>(disp >> 4) & 0x1FFFFFULL;
    if (rel.type == R_IA_64_PCREL21M)
      slots[slot] = patchPCRel21M(slots[slot], d21);
    else if (rel.type == R_IA_64_PCREL21F)
      slots[slot] = patchPCRel21F(slots[slot], d21);
    else
      slots[slot] = patchPCRel21B(slots[slot], d21);
    break;
  }
  case R_IA_64_PCREL60B: {
    int64_t disp = static_cast<int64_t>(val) + static_cast<int64_t>(slot);
    checkAlignment(ctx, loc, static_cast<uint64_t>(disp), 16, rel);
    uint64_t majorOp = (slots[2] >> 37) & 0xFULL;
    bool isBrl = (tmpl == 0x04 || tmpl == 0x05) &&
                 ((majorOp == 0xC && ((slots[2] >> 6) & 0x7ULL) == 0) ||
                  majorOp == 0xD);
    // Optional Pass 1 contraction: rewrite in-range MLX brl -> MBB br in place
    // (skipped under --emit-relocs so emitted relocations match bundle slots).
    if (ctx.arg.relax && !ctx.arg.emitRelocs && isBrl && isInt<25>(disp)) {
      tmpl = (tmpl & 1U) ? 0x13 : 0x12; // MLX -> MBB preserving end stop bit.
      slots[1] = kNopB;
      slots[2] &= ~(1ULL << 40); // brl.cond (0xC) -> br.cond (0x4), brl.call (0xD) -> br.call (0x5).
      uint64_t d21 = static_cast<uint64_t>(disp >> 4) & 0x1FFFFFULL;
      slots[2] = patchPCRel21B(slots[2], d21);
    } else {
      uint64_t d60 = static_cast<uint64_t>(disp >> 4) & ((1ULL << 60) - 1);
      patchPCRel60B(slots[1], slots[2], d60);
    }
    break;
  }
  case R_IA_64_LDXMOV:
    return;
  default:
    llvm_unreachable("unhandled IA-64 relocation");
  }

  packBundle(bundle, tmpl, slots);
}

// PLT0 header (3 bundles = 48 bytes):
// Entered from MIN_PLT with r1 (gp) = module's gp and r15 = .rela.plt index.
// Both FULL_PLT and direct @pltoff indirect calls enter MIN_PLT with r1
// holding the module's runtime gp.
// Loads DT_IA_64_PLT_RESERVE (.got.plt) = {link_map, resolver_ip, resolver_gp}
// and transfers control to the dynamic linker resolver.
void IA64::writePltHeader(uint8_t *buf) const {
  uint64_t gp = getIA64Gp(ctx);
  int64_t reserveOff = static_cast<int64_t>(ctx.in.gotPlt->getVA() - gp);
  if (!isInt<22>(reserveOff))
    Err(ctx) << "IA-64 PLT0 .got.plt offset out of signed 22-bit GP range: "
             << reserveOff;

  // Bundle 0 [M;;MI;;] (template 0x0B):
  //   addl r2 = @gprel(.got.plt), gp ;;   // r2 = &.got.plt[0]
  //   ld8  r16 = [r2], 8                  // link_map
  //   nop.i 0 ;;
  uint64_t b0[3] = {encodeAddl(2, 1, reserveOff),
                    encodeLd8PostInc(16, 2, 8, /*acq=*/false), kNopI};
  packBundle(buf, 0x0B, b0);

  // Bundle 1 [M;;MI;;] (template 0x0B):
  //   ld8 r17 = [r2], 8 ;;                // resolver_ip
  //   ld8 r1 = [r2]                       // resolver_gp
  //   nop.i 0 ;;
  uint64_t b1[3] = {encodeLd8PostInc(17, 2, 8, /*acq=*/false), encodeLd8(1, 2),
                    kNopI};
  packBundle(buf + 16, 0x0B, b1);

  // Bundle 2 [MIB;;] (template 0x11):
  //   nop.m 0
  //   mov b6 = r17
  //   br.cond.sptk.many b6 ;;
  uint64_t b2[3] = {kNopM, encodeMovToBr(6, 17), encodeBrCondInd(6)};
  packBundle(buf + 32, 0x11, b2);
}

// Per-symbol PLT entry (3 bundles = 48 bytes):
// - Bundles 0..1 (32 bytes): FULL_PLT (direct call target; uses ld8.acq for
//   thread-safe lazy binding and preserves caller's gp in r14 for PLT0).
// - Bundle 2 (16 bytes): MIN_PLT (initial .IA_64.pltoff target for lazy
//   binding; loads .rela.plt index into r15 and branches to PLT0).
void IA64::writePlt(uint8_t *buf, const Symbol &sym,
                    uint64_t pltEntryAddr) const {
  uint64_t gp = getIA64Gp(ctx);
  uint64_t pltOffVA = ctx.in.ia64PltOff->getEntryVA(sym, 0);
  int64_t pltOffDisp = static_cast<int64_t>(pltOffVA - gp);
  if (!isInt<22>(pltOffDisp))
    Err(ctx) << "IA-64 PLT .IA_64.pltoff offset out of signed 22-bit GP range: "
             << pltOffDisp;

  // Bundle 0 [M;;MI;;] (template 0x0B) — FULL_PLT part 1:
  //   addl    r15 = @pltoff(sym), gp ;;
  //   ld8.acq r16 = [r15], 8
  //   mov     r14 = gp ;;
  uint64_t b0[3] = {encodeAddl(15, 1, pltOffDisp),
                    encodeLd8PostInc(16, 15, 8, /*acq=*/true),
                    encodeMovReg(14, 1)};
  packBundle(buf, 0x0B, b0);

  // Bundle 1 [MIB;;] (template 0x11) — FULL_PLT part 2:
  //   ld8 r1 = [r15]
  //   mov b6 = r16
  //   br.cond.sptk.many b6 ;;
  uint64_t b1[3] = {encodeLd8(1, 15), encodeMovToBr(6, 16), encodeBrCondInd(6)};
  packBundle(buf + 16, 0x11, b1);

  // Bundle 2 [MIB;;] (template 0x11) — MIN_PLT (at pltEntryAddr + 32):
  //   mov   r15 = pltIdx
  //   nop.i 0
  //   br.cond.sptk.few PLT0 ;;
  uint64_t pltIdx = sym.getPltIdx(ctx);
  int64_t toPlt0 =
      static_cast<int64_t>(ctx.in.plt->getVA() - (pltEntryAddr + 32));
  if (!isInt<22>(static_cast<int64_t>(pltIdx)))
    Err(ctx) << "IA-64 PLT index out of signed 22-bit range: " << pltIdx;
  if (!isInt<25>(toPlt0) || (toPlt0 & 0xF) != 0)
    Err(ctx) << "IA-64 MIN_PLT branch to PLT0 out of range: " << toPlt0;
  uint64_t b2[3] = {encodeAddl(15, 0, static_cast<int64_t>(pltIdx)), kNopI,
                    encodeBrCondDisp(toPlt0)};
  packBundle(buf + 32, 0x11, b2);
}

void elf::setIA64TargetInfo(Ctx &ctx) { ctx.target.reset(new IA64(ctx)); }
