//===- Alpha.cpp ----------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "InputFiles.h"
#include "RelocScan.h"
#include "Symbols.h"
#include "SyntheticSections.h"
#include "Target.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"

using namespace llvm;
using namespace llvm::object;
using namespace llvm::support::endian;
using namespace llvm::ELF;
using namespace lld;
using namespace lld::elf;

namespace {
class Alpha final : public TargetInfo {
public:
  explicit Alpha(Ctx &);
  uint32_t calcEFlags() const override;
  RelExpr getRelExpr(RelType type, const Symbol &s,
                     const uint8_t *loc) const override;
  RelType getDynRel(RelType type) const override;
  template <class RelTy>
  void scanSectionImpl(InputSectionBase &sec, Relocs<RelTy> rels,
                       unsigned shard);
  void scanSection(InputSectionBase &sec, unsigned shard) override;
  void writeGotPlt(uint8_t *buf, const Symbol &s) const override;
  void writePltHeader(uint8_t *buf) const override;
  void writePlt(uint8_t *buf, const Symbol &sym,
                uint64_t pltEntryAddr) const override;
  void relocate(uint8_t *loc, const Relocation &rel,
                uint64_t val) const override;
};
} // namespace

Alpha::Alpha(Ctx &ctx) : TargetInfo(ctx) {
  copyRel = R_ALPHA_COPY;
  gotRel = R_ALPHA_GLOB_DAT;
  pltRel = R_ALPHA_JMP_SLOT;
  relativeRel = R_ALPHA_RELATIVE;
  symbolicRel = R_ALPHA_REFQUAD;
  tlsGotRel = R_ALPHA_TPREL64;
  tlsModuleIndexRel = R_ALPHA_DTPMOD64;
  tlsOffsetRel = R_ALPHA_DTPREL64;

  gotEntrySize = 8;
  gotPltHeaderEntriesNum = 2;
  pltHeaderSize = 36;
  pltEntrySize = 4;
  bool openbsd = ctx.arg.osabi == ELFOSABI_OPENBSD ||
                 StringRef(ctx.arg.emulation).starts_with("elf64alpha_obsd");
  defaultImageBase = openbsd ? 0x2000000 : 0x120000000;
  defaultCommonPageSize = 0x2000;
  defaultMaxPageSize = 0x10000;

  // call_pal 0x80 (bugchk) is used as a four-byte trap instruction.
  trapInstr = {0x80, 0x00, 0x00, 0x00};
}

uint32_t Alpha::calcEFlags() const {
  uint32_t flags = 0;
  for (InputFile *f : ctx.objectFiles)
    flags |= cast<ObjFile<ELF64LE>>(f)->getObj().getHeader().e_flags;
  return flags;
}

// Only handles relocations used by relocateNonAlloc and preprocessRelocs.
RelExpr Alpha::getRelExpr(RelType type, const Symbol &s,
                          const uint8_t *loc) const {
  if (s.isGnuIFunc()) {
    Err(ctx) << "Alpha ELF IFUNC relocations are unsupported";
    return R_NONE;
  }
  switch (type) {
  case R_ALPHA_NONE:
    return R_NONE;
  case R_ALPHA_LITUSE:
    // Semantic marker consumed by Alpha link-time relaxations.  Until those
    // relaxations are implemented, retain it as a no-op relocation.
    return R_RELAX_HINT;
  case R_ALPHA_REFLONG:
  case R_ALPHA_REFQUAD:
    return R_ABS;
  case R_ALPHA_GPREL32:
    ctx.in.got->hasGotOffRel.store(true, std::memory_order_relaxed);
    return R_GOTREL;
  case R_ALPHA_BRADDR:
  case R_ALPHA_HINT:
  case R_ALPHA_BRSGP:
  case R_ALPHA_SREL16:
  case R_ALPHA_SREL32:
  case R_ALPHA_SREL64:
    return R_PC;
  case R_ALPHA_DTPREL64:
  case R_ALPHA_DTPRELHI:
  case R_ALPHA_DTPRELLO:
  case R_ALPHA_DTPREL16:
    return R_DTPREL;
  default:
    Err(ctx) << getErrorLoc(ctx, loc) << "unknown Alpha relocation (" << type.v
             << ") against symbol " << &s;
    return R_NONE;
  }
}

template <class RelTy>
void Alpha::scanSectionImpl(InputSectionBase &sec, Relocs<RelTy> rels,
                            unsigned shard) {
  RelocScan rs(ctx, &sec, shard);
  sec.relocations.reserve(rels.size());
  const uint64_t secSize = sec.content().size();

  for (auto it = rels.begin(), end = rels.end(); it != end; ++it) {
    const RelTy &rel = *it;
    RelType type = rel.getType(false);
    if (type == R_ALPHA_NONE || type == R_ALPHA_LITUSE)
      continue;
    uint32_t symIdx = rel.getSymbol(false);
    Symbol &sym = sec.file->getSymbol(symIdx);
    uint64_t offset = rel.r_offset;
    if (sym.isGnuIFunc()) {
      Err(ctx) << "Alpha ELF IFUNC relocations are unsupported";
      continue;
    }
    if (sym.isUndefined() && symIdx != 0 &&
        rs.maybeReportUndefined(cast<Undefined>(sym), offset))
      continue;
    int64_t addend = rs.getAddend(rel, type);
    RelExpr expr;
    switch (type) {
    case R_ALPHA_REFLONG:
    case R_ALPHA_REFQUAD:
      expr = R_ABS;
      break;
    case R_ALPHA_GPREL32:
    case R_ALPHA_GPRELHIGH:
    case R_ALPHA_GPRELLOW:
    case R_ALPHA_GPREL16:
      ctx.in.got->hasGotOffRel.store(true, std::memory_order_relaxed);
      expr = R_GOTREL;
      break;
    case R_ALPHA_LITERAL: {
      if (addend != 0) {
        Err(ctx) << "R_ALPHA_LITERAL with a non-zero addend is unsupported";
        continue;
      }
      // Under DT_ALPHA_PLTRO, calls to preemptible functions load the target
      // address into $27 via R_ALPHA_LITERAL paired with R_ALPHA_LITUSE
      // (3 = JSR or 6 = JSRDIRECT). Route those slots through .got.plt so they
      // initialize to the 4-byte read-only PLT stub and resolve lazily via
      // R_ALPHA_JMP_SLOT.
      bool isCallLit = false;
      if (sym.isPreemptible && sym.isFunc()) {
        for (auto next = std::next(it); next != end; ++next) {
          RelType nextType = next->getType(false);
          if (nextType == R_ALPHA_LITUSE) {
            int64_t lituseKind = rs.getAddend(*next, nextType);
            if (lituseKind == 3 || lituseKind == 6) {
              isCallLit = true;
              break;
            }
            continue;
          }
          break;
        }
      }
      if (isCallLit) {
        ctx.in.got->hasGotOffRel.store(true, std::memory_order_relaxed);
        expr = R_GOTPLT_GOTREL;
      } else {
        expr = R_GOT_OFF;
      }
      break;
    }
    case R_ALPHA_GPDISP:
      if (offset > secSize || secSize - offset < 4 || addend <= 0 ||
          (addend & 3) != 0 ||
          static_cast<uint64_t>(addend) > secSize - offset - 4) {
        Err(ctx) << sec.getLocation(offset) << ": R_ALPHA_GPDISP addend ("
                 << addend << ") is out of range or misaligned";
        continue;
      }
      ctx.in.got->hasGotOffRel.store(true, std::memory_order_relaxed);
      expr = R_GOTONLY_PC;
      break;
    case R_ALPHA_BRADDR:
      if (sym.isPreemptible) {
        Err(ctx) << sec.getLocation(offset)
                 << ": R_ALPHA_BRADDR cannot be used against preemptible symbol '"
                 << sym.getName() << "' under DT_ALPHA_PLTRO";
        continue;
      }
      expr = R_PC;
      break;
    case R_ALPHA_HINT:
    case R_ALPHA_BRSGP:
    case R_ALPHA_SREL16:
    case R_ALPHA_SREL32:
    case R_ALPHA_SREL64:
      expr = R_PC;
      break;
    case R_ALPHA_DTPMOD64:
      if (!ctx.arg.shared && !sym.isPreemptible) {
        // In an executable, a non-preemptible TLS symbol always belongs to
        // module 1 (the main executable).
        sec.addReloc({R_ADDEND, type, offset, 1, &sym});
      } else if (!(sec.flags & SHF_WRITE) && ctx.arg.zText) {
        Err(ctx) << sec.getLocation(offset) << ": relocation " << type
                 << " cannot be used against "
                 << (sym.isPreemptible ? "preemptible " : "local ")
                 << "symbol; recompile with -fPIC";
      } else if (sym.isPreemptible) {
        ctx.in.relaDyn->addReloc<true>(
            {R_ALPHA_DTPMOD64, &sec, offset, /*isAgainstSymbol=*/true, sym, 0,
             R_ADDEND},
            shard);
      } else {
        ctx.in.relaDyn->addReloc<true>({R_ALPHA_DTPMOD64, &sec, offset}, shard);
      }
      continue;
    case R_ALPHA_DTPREL64:
    case R_ALPHA_DTPRELHI:
    case R_ALPHA_DTPRELLO:
    case R_ALPHA_DTPREL16:
      expr = R_DTPREL;
      break;
    case R_ALPHA_TPREL64:
    case R_ALPHA_TPRELHI:
    case R_ALPHA_TPRELLO:
    case R_ALPHA_TPREL16:
      if (rs.checkTlsLe(offset, sym, type))
        continue;
      expr = R_TPREL;
      break;
    case R_ALPHA_GOTTPREL:
      if (addend != 0) {
        Err(ctx) << sec.getLocation(offset)
                 << ": R_ALPHA_GOTTPREL with a non-zero addend is unsupported";
        continue;
      }
      rs.handleTlsIe</*enableIeToLe=*/false>(R_GOT_OFF, type, offset, addend,
                                             sym);
      continue;
    case R_ALPHA_GOTDTPREL:
    case R_ALPHA_TLSGD:
    case R_ALPHA_TLSLDM:
      Err(ctx) << sec.getLocation(offset)
               << ": Alpha GOT-based TLS relocation is not supported yet ("
               << type.v << ") against symbol " << &sym;
      continue;
    default:
      Err(ctx) << sec.getLocation(offset) << ": unknown Alpha relocation ("
               << type.v << ") against symbol " << &sym;
      continue;
    }
    rs.process(expr, type, offset, sym, addend);
  }
}

void Alpha::scanSection(InputSectionBase &sec, unsigned shard) {
  elf::scanSection1<ELF64LE>(*this, sec, shard);
}

RelType Alpha::getDynRel(RelType type) const {
  if (type == R_ALPHA_REFLONG || type == R_ALPHA_REFQUAD)
    return type;
  return R_ALPHA_NONE;
}

void Alpha::writeGotPlt(uint8_t *buf, const Symbol &s) const {
  write64le(buf, s.getPltVA(ctx));
}

// Alpha secure read-only PLT (DT_ALPHA_PLTRO), required by OpenBSD ld.so and
// supported by modern glibc.
//
// Each 4-byte PLT entry branches to +32 (`br $31, .plt+32`), preserving
// $27 = entry VA. The instruction at +32 executes `br $28, .plt`, setting
// $28 = .plt + 36 and jumping to +0. The header computes the .rela.plt byte
// offset into $25 = 24 * index, loads _dl_bind_start into $27 from .got.plt[0]
// and the link map into $28 from .got.plt[1], and transfers to _dl_bind_start.
void Alpha::writePltHeader(uint8_t *buf) const {
  uint64_t pltVA = ctx.in.plt->getVA();
  uint64_t gotPltVA = ctx.in.gotPlt->getVA();
  int64_t ofs = static_cast<int64_t>(gotPltVA - (pltVA + pltHeaderSize));
  if (!isInt<32>(ofs) || !isInt<32>(ofs + 0x8000))
    Err(ctx) << "Alpha secure PLT .got.plt displacement out of 32-bit range";

  uint32_t hi = ((ofs + 0x8000) >> 16) & 0xffff;
  uint32_t lo = ofs & 0xffff;
  uint32_t backDisp = static_cast<uint32_t>(-static_cast<int32_t>(pltHeaderSize) >> 2) & 0x1fffff;

  write32le(buf + 0, 0x437c0539);           // subq   $27, $28, $25
  write32le(buf + 4, 0x279c0000 | hi);      // ldah   $28, hi($28)
  write32le(buf + 8, 0x43390579);           // s4subq $25, $25, $25
  write32le(buf + 12, 0x239c0000 | lo);     // lda    $28, lo($28)
  write32le(buf + 16, 0xa77c0000);          // ldq    $27, 0($28)
  write32le(buf + 20, 0x43390419);          // addq   $25, $25, $25
  write32le(buf + 24, 0xa79c0008);          // ldq    $28, 8($28)
  write32le(buf + 28, 0x6bfb0000);          // jmp    $31, ($27), 0
  write32le(buf + 32, 0xc3800000 | backDisp); // br   $28, .plt
}

void Alpha::writePlt(uint8_t *buf, const Symbol &sym,
                     uint64_t pltEntryAddr) const {
  uint64_t target = ctx.in.plt->getVA() + pltHeaderSize - 4;
  int64_t disp = (static_cast<int64_t>(target) -
                  static_cast<int64_t>(pltEntryAddr + 4)) >>
                 2;
  if (!isInt<21>(disp))
    Err(ctx) << "Alpha PLT entry out of branch range";
  write32le(buf, 0xc3e00000 | (static_cast<uint32_t>(disp) & 0x1fffff)); // br $31, .plt+32
}

void Alpha::relocate(uint8_t *loc, const Relocation &rel, uint64_t val) const {
  auto writeImm16 = [&](uint64_t v) {
    write32le(loc, (read32le(loc) & 0xffff0000) | (v & 0xffff));
  };
  auto writeHi16 = [&](int64_t v) {
    checkInt(ctx, loc, v + 0x8000, 32, rel);
    writeImm16((v + 0x8000) >> 16);
  };

  switch (rel.type) {
  case R_ALPHA_NONE:
  case R_ALPHA_LITUSE:
    return;
  case R_ALPHA_REFLONG:
    checkIntUInt(ctx, loc, val, 32, rel);
    write32le(loc, val);
    return;
  case R_ALPHA_REFQUAD:
    write64le(loc, val);
    return;
  case R_ALPHA_GPREL32: {
    int64_t v = static_cast<int64_t>(val) - 0x8000;
    checkInt(ctx, loc, v, 32, rel);
    write32le(loc, v);
    return;
  }
  case R_ALPHA_LITERAL:
  case R_ALPHA_GOTTPREL: {
    if (rel.addend != 0) {
      Err(ctx) << (rel.type == R_ALPHA_LITERAL ? "R_ALPHA_LITERAL"
                                               : "R_ALPHA_GOTTPREL")
               << " with a non-zero addend is unsupported";
      return;
    }
    int64_t v = static_cast<int64_t>(val) - 0x8000;
    checkInt(ctx, loc, v, 16, rel);
    writeImm16(v);
    return;
  }
  case R_ALPHA_GPDISP: {
    // The relocation addend is the distance from the ldah carrying the
    // relocation to its paired lda.  It is not part of the GP displacement.
    int64_t v = static_cast<int64_t>(val) - rel.addend + 0x8000;
    writeHi16(v);
    uint8_t *lo = loc + rel.addend;
    write32le(lo, (read32le(lo) & 0xffff0000) | (v & 0xffff));
    return;
  }
  case R_ALPHA_GPRELHIGH: {
    int64_t v = static_cast<int64_t>(val) - 0x8000;
    writeHi16(v);
    return;
  }
  case R_ALPHA_GPRELLOW: {
    int64_t v = static_cast<int64_t>(val) - 0x8000;
    writeImm16(v);
    return;
  }
  case R_ALPHA_GPREL16: {
    int64_t v = static_cast<int64_t>(val) - 0x8000;
    checkInt(ctx, loc, v, 16, rel);
    writeImm16(v);
    return;
  }
  case R_ALPHA_BRADDR:
  case R_ALPHA_BRSGP: {
    int64_t v = static_cast<int64_t>(val) - 4;
    if (rel.type == R_ALPHA_BRSGP) {
      uint8_t other = rel.sym ? (rel.sym->stOther & 0xfc) : 0;
      if (other == ELF::STO_ALPHA_STD_GPLOAD) {
        v += 8;
      } else if (other != ELF::STO_ALPHA_NOPV) {
        auto diag = Err(ctx);
        diag << getErrorLoc(ctx, loc) << "R_ALPHA_BRSGP relocation against ";
        if (rel.sym)
          diag << "symbol '" << rel.sym << "'";
        else
          diag << "unnamed symbol";
        diag << " without STO_ALPHA_NOPV or STO_ALPHA_STD_GPLOAD";
        return;
      }
    }
    checkAlignment(ctx, loc, v, 4, rel);
    int64_t disp = v >> 2;
    checkInt(ctx, loc, disp, 21, rel);
    write32le(loc, (read32le(loc) & 0xffe00000) | (disp & 0x1fffff));
    return;
  }
  case R_ALPHA_HINT: {
    int64_t v = static_cast<int64_t>(val) - 4;
    checkAlignment(ctx, loc, v, 4, rel);
    int64_t disp = v >> 2;
    checkInt(ctx, loc, disp, 14, rel);
    write32le(loc, (read32le(loc) & 0xffffc000) | (disp & 0x3fff));
    return;
  }
  case R_ALPHA_SREL16:
    checkInt(ctx, loc, val, 16, rel);
    write16le(loc, val);
    return;
  case R_ALPHA_SREL32:
    checkInt(ctx, loc, val, 32, rel);
    write32le(loc, val);
    return;
  case R_ALPHA_SREL64:
    write64le(loc, val);
    return;
  case R_ALPHA_DTPMOD64:
    write64le(loc, val);
    return;
  case R_ALPHA_DTPREL64:
  case R_ALPHA_TPREL64:
    write64le(loc, val);
    return;
  case R_ALPHA_DTPRELHI:
  case R_ALPHA_TPRELHI:
    writeHi16(static_cast<int64_t>(val));
    return;
  case R_ALPHA_DTPRELLO:
  case R_ALPHA_TPRELLO:
    writeImm16(val);
    return;
  case R_ALPHA_DTPREL16:
  case R_ALPHA_TPREL16:
    checkInt(ctx, loc, val, 16, rel);
    writeImm16(val);
    return;
  default:
    Err(ctx) << getErrorLoc(ctx, loc) << "unrecognized Alpha relocation "
             << rel.type.v;
  }
}

void elf::setAlphaTargetInfo(Ctx &ctx) { ctx.target.reset(new Alpha(ctx)); }
