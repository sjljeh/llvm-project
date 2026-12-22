//===- Chunks.cpp ---------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "Chunks.h"
#include "COFFLinkerContext.h"
#include "InputFiles.h"
#include "SymbolTable.h"
#include "Symbols.h"
#include "Target.h"
#include "Writer.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/DebugInfo/PDB/Native/RawTypes.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <iterator>

using namespace llvm;
using namespace llvm::object;
using namespace llvm::support;
using namespace llvm::support::endian;
using namespace llvm::COFF;
using llvm::support::ulittle32_t;

namespace lld::coff {

Symbol *SectionChunk::symbol_iterator::operator*() const {
  if (file->symtab.ctx.target &&
      (file->symtab.ctx.target->isMetadataRelocation(*I) ||
       file->symtab.ctx.target->isAddendRelocation(*I)))
    return nullptr;
  return file->getSymbol(I->SymbolTableIndex);
}

SectionChunk::SectionChunk(ObjFile *f, const coff_section *h, Kind k)
    : Chunk(k), file(f), header(h), repl(this) {
  // Initialize relocs.
  if (file)
    setRelocs(file->getCOFFObj()->getRelocations(header));

  // Initialize sectionName.
  StringRef sectionName;
  if (file) {
    if (Expected<StringRef> e = file->getCOFFObj()->getSectionName(header))
      sectionName = *e;
  }
  sectionNameData = sectionName.data();
  sectionNameSize = sectionName.size();

  uint32_t align = header->getAlignment();
  // Import directory entries (.idata$2) and their null terminator (.idata$3)
  // are 32-bit word structures (IMAGE_IMPORT_DESCRIPTOR). Legacy long-format
  // import libraries may mark them 1-byte aligned; enforce at least 4-byte
  // alignment so the import directory table is always word-aligned.
  if (sectionName == ".idata$2" || sectionName == ".idata$3")
    align = std::max(align, 4u);
  // .pdata is a packed array of 4-byte-aligned RUNTIME_FUNCTION records;
  // over-aligned .pdata chunks would insert zero padding between entries and
  // corrupt sortExceptionTable().
  if (sectionName == ".pdata" || sectionName.starts_with(".pdata$"))
    align = 4u;
  setAlignment(align);

  hasData = !(header->Characteristics & IMAGE_SCN_CNT_UNINITIALIZED_DATA);

  // If linker GC is disabled, every chunk starts out alive.  If linker GC is
  // enabled, treat non-comdat sections as roots. Generally optimized object
  // files will be built with -ffunction-sections or /Gy, so most things worth
  // stripping will be in a comdat.
  if (file)
    live = !file->symtab.ctx.config.doGC || !isCOMDAT();
  else
    live = true;
}

MachineTypes SectionChunk::getMachine() const {
  MachineTypes machine = file->getMachineType();
  // On ARM64EC, the IMAGE_SCN_GPREL flag is repurposed to indicate that section
  // code is x86_64. This enables embedding x86_64 code within ARM64EC object
  // files. MSVC uses this for export thunks in .exp files.
  if (isArm64EC(machine) && (header->Characteristics & IMAGE_SCN_GPREL))
    machine = AMD64;
  return machine;
}

// SectionChunk is one of the most frequently allocated classes, so it is
// important to keep it as compact as possible. As of this writing, the number
// below is the size of this class on x64 platforms.
static_assert(sizeof(SectionChunk) <= 88, "SectionChunk grew unexpectedly");

static void maybeReportRelocationToDiscarded(const SectionChunk *fromChunk,
                                             Defined *sym,
                                             const coff_relocation &rel,
                                             bool isMinGW) {
  // Don't report these errors when the relocation comes from a debug info
  // section or in mingw mode. MinGW mode object files (built by GCC) can
  // have leftover sections with relocations against discarded comdat
  // sections. Such sections are left as is, with relocations untouched.
  if (fromChunk->isCodeView() || fromChunk->isDWARF() || isMinGW)
    return;

  // Get the name of the symbol. If it's null, it was discarded early, so we
  // have to go back to the object file.
  ObjFile *file = fromChunk->file;
  std::string name;
  if (sym) {
    name = toString(file->symtab.ctx, *sym);
  } else {
    COFFSymbolRef coffSym =
        check(file->getCOFFObj()->getSymbol(rel.SymbolTableIndex));
    name = maybeDemangleSymbol(
        file->symtab.ctx, check(file->getCOFFObj()->getSymbolName(coffSym)));
  }

  std::vector<std::string> symbolLocations =
      getSymbolLocations(file, rel.SymbolTableIndex);

  std::string out;
  llvm::raw_string_ostream os(out);
  os << "relocation against symbol in discarded section: " + name;
  for (const std::string &s : symbolLocations)
    os << s;
  error(out);
}

void SectionChunk::writeTo(uint8_t *buf) const {
  if (!hasData)
    return;
  // Copy section contents from source object file to output file.
  ArrayRef<uint8_t> a = getContents();
  if (!a.empty())
    memcpy(buf, a.data(), a.size());

  // Apply relocations.
  size_t inputSize = getSize();
  for (const coff_relocation &rel : getRelocs()) {
    if (file->symtab.ctx.target->isMetadataRelocation(rel))
      continue;

    // Check for an invalid relocation offset. This check isn't perfect, because
    // we don't have the relocation size, which is only known after checking the
    // machine and relocation type. As a result, a relocation may overwrite the
    // beginning of the following input section.
    if (rel.VirtualAddress >= inputSize) {
      error("relocation points beyond the end of its parent section");
      continue;
    }

    applyRelocation(buf + rel.VirtualAddress, rel);
  }
}

void SectionChunk::applyRelocation(uint8_t *off,
                                   const coff_relocation &rel) const {
  COFFLinkerContext &ctx = file->symtab.ctx;
  if (ctx.target->isMetadataRelocation(rel))
    return;
  if (ctx.target->isAddendRelocation(rel)) {
    uint64_t p = rva + rel.VirtualAddress;
    ctx.target->applyRelocation(*this, off, rel, nullptr, 0, p);
    return;
  }

  auto *sym = dyn_cast_or_null<Defined>(file->getSymbol(rel.SymbolTableIndex));

  // Get the output section of the symbol for this relocation.  The output
  // section is needed to compute SECREL and SECTION relocations used in debug
  // info.
  Chunk *c = sym ? sym->getChunk() : nullptr;
  OutputSection *os = c ? ctx.getOutputSection(c) : nullptr;
  if (os && ctx.tlsTemplateSection && ctx.mergedTlsChunks.contains(c))
    os = ctx.tlsTemplateSection;

  // Skip the relocation if it refers to a discarded section, and diagnose it
  // as an error if appropriate. If a symbol was discarded early, it may be
  // null. If it was discarded late, the output section will be null, unless
  // it was an absolute or synthetic symbol.
  if (!sym ||
      (!os && !isa<DefinedAbsolute>(sym) && !isa<DefinedSynthetic>(sym))) {
    maybeReportRelocationToDiscarded(this, sym, rel, ctx.config.mingw);
    return;
  }

  uint64_t s = sym->getRVA();

  // A 32-bit absolute address (which x64 instructions sign-extend) must stay
  // below 2GB, also after the image is relocated: link.exe rejects it
  // (LNK2017) in a relocatable large address aware image, or where the
  // address isn't below 2GB. Without the check it would be truncated.
  if (rel.Type == IMAGE_REL_AMD64_ADDR32 && getMachine() == AMD64 &&
      !isa<DefinedAbsolute>(sym) && !ctx.config.mingw) {
    int64_t addend = SignExtend64<32>(read32le(off));
    uint64_t va = s + ctx.config.imageBase + static_cast<uint64_t>(addend);
    bool laa = ctx.config.largeAddressAware && ctx.config.relocatable;
    if (laa || va >= 0x80000000) {
      bool isOOR = !laa && va >= 0x80000000;
      Err(ctx) << "IMAGE_REL_AMD64_ADDR32 relocation to '" << sym->getName()
               << "' in " << file
               << (isOOR ? " is out of range"
                         : " is invalid without /largeaddressaware:no");
      return;
    }
  }
  if (rel.Type == IMAGE_REL_IA64_DIR32 && getMachine() == IA64 &&
      !isa<DefinedAbsolute>(sym) && !ctx.config.mingw) {
    bool laa = ctx.config.largeAddressAware && ctx.config.relocatable;
    int64_t addend =
        SignExtend64<32>(read32le(off)) + getIA64TrailingAddend(*this, rel);
    if (laa || !isUInt<32>(s + ctx.config.imageBase + addend)) {
      Err(ctx) << "IMAGE_REL_IA64_DIR32 relocation to '" << sym->getName()
               << "' in " << file
               << (laa ? " is invalid without /largeaddressaware:no"
                       : " is out of range");
      return;
    }
  }
  if (rel.Type == IMAGE_REL_RISCV64_ADDR32 && getMachine() == RISCV64 &&
      !isa<DefinedAbsolute>(sym) && !ctx.config.mingw) {
    bool laa = (ctx.config.largeAddressAware || ctx.config.highEntropyVA) &&
               ctx.config.relocatable;
    int64_t addend = SignExtend64<32>(read32le(off));
    if (laa || !isUInt<32>(s + ctx.config.imageBase +
                           static_cast<uint64_t>(addend))) {
      Err(ctx) << "IMAGE_REL_RISCV64_ADDR32 relocation to '" << sym->getName()
               << "' in " << file
               << (laa ? " is invalid without /largeaddressaware:no"
                       : " is out of range");
      return;
    }
  }

  // Compute the RVA of the relocation for relative relocations.
  uint64_t p = rva + rel.VirtualAddress;
  ctx.target->applyRelocation(*this, off, rel, os, s, p);
}

// Defend against unsorted relocations. This may be overly conservative.
void SectionChunk::sortRelocations() {
  bool isPPC = getMachine() == IMAGE_FILE_MACHINE_POWERPC;
  bool isIA64 = getMachine() == IMAGE_FILE_MACHINE_IA64;
  auto isImglue = [&](const coff_relocation &r) {
    return isPPC && (r.Type & IMAGE_REL_PPC_TYPEMASK) == IMAGE_REL_PPC_IMGLUE;
  };
  auto isIA64Addend = [&](const coff_relocation &r) {
    return isIA64 && r.Type == IMAGE_REL_IA64_ADDEND;
  };
  // PowerPC IMGLUE and IA-64 ADDEND records do not store section offsets in
  // VirtualAddress; ignore them when checking offset order.
  uint32_t prevVa = 0;
  bool hasPrev = false, unsorted = false;
  for (const coff_relocation &r : getRelocs()) {
    if (isImglue(r) || isIA64Addend(r))
      continue;
    if (hasPrev && r.VirtualAddress < prevVa) {
      unsorted = true;
      break;
    }
    prevVa = r.VirtualAddress;
    hasPrev = true;
  }
  if (!unsorted)
    return;
  warn("some relocations in " + file->getName() + " are not sorted");
  MutableArrayRef<coff_relocation> newRelocs(
      bAlloc().Allocate<coff_relocation>(relocsSize), relocsSize);
  if (isIA64) {
    // Keep each trailing IMAGE_REL_IA64_ADDEND attached to the relocation it
    // modifies.
    SmallVector<std::pair<uint32_t, uint32_t>, 0> groups;
    for (uint32_t i = 0; i < relocsSize;) {
      uint32_t start = i++;
      while (i < relocsSize && isIA64Addend(relocsData[i]))
        ++i;
      groups.emplace_back(start, i - start);
    }
    llvm::stable_sort(groups, [&](std::pair<uint32_t, uint32_t> l,
                                  std::pair<uint32_t, uint32_t> r) {
      return relocsData[l.first].VirtualAddress <
             relocsData[r.first].VirtualAddress;
    });
    uint32_t out = 0;
    for (auto [start, count] : groups) {
      memcpy(newRelocs.data() + out, relocsData + start,
             count * sizeof(coff_relocation));
      out += count;
    }
    setRelocs(newRelocs);
    return;
  }
  memcpy(newRelocs.data(), relocsData, relocsSize * sizeof(coff_relocation));
  auto cmpByVa = [&](const coff_relocation &l, const coff_relocation &r) {
    bool li = isImglue(l), ri = isImglue(r);
    if (li != ri)
      return !li;
    if (li)
      return false;
    return l.VirtualAddress < r.VirtualAddress;
  };
  // Use stable_sort so PAIR metadata records stay adjacent to their HI reloc.
  llvm::stable_sort(newRelocs, cmpByVa);
  setRelocs(newRelocs);
}

// Similar to writeTo, but suitable for relocating a subsection of the overall
// section.
void SectionChunk::writeAndRelocateSubsection(ArrayRef<uint8_t> sec,
                                              ArrayRef<uint8_t> subsec,
                                              uint32_t &nextRelocIndex,
                                              uint8_t *buf) const {
  assert(!subsec.empty() && !sec.empty());
  assert(sec.begin() <= subsec.begin() && subsec.end() <= sec.end() &&
         "subsection is not part of this section");
  size_t vaBegin = std::distance(sec.begin(), subsec.begin());
  size_t vaEnd = std::distance(sec.begin(), subsec.end());
  memcpy(buf, subsec.data(), subsec.size());
  for (; nextRelocIndex < relocsSize; ++nextRelocIndex) {
    const coff_relocation &rel = relocsData[nextRelocIndex];
    if (file->symtab.ctx.target->isMetadataRelocation(rel))
      continue;
    // Only apply relocations that apply to this subsection. These checks
    // assume that all subsections completely contain their relocations.
    // Relocations must not straddle the beginning or end of a subsection.
    if (rel.VirtualAddress < vaBegin)
      continue;
    if (rel.VirtualAddress + 1 >= vaEnd)
      break;
    applyRelocation(&buf[rel.VirtualAddress - vaBegin], rel);
  }
}

void SectionChunk::addAssociative(SectionChunk *child) {
  // Insert the child section into the list of associated children. Keep the
  // list ordered by section name so that ICF does not depend on section order.
  assert(child->assocChildren == nullptr &&
         "associated sections cannot have their own associated children");
  SectionChunk *prev = this;
  SectionChunk *next = assocChildren;
  for (; next != nullptr; prev = next, next = next->assocChildren) {
    if (next->getSectionName() <= child->getSectionName())
      break;
  }

  // Insert child between prev and next.
  assert(prev->assocChildren == next);
  prev->assocChildren = child;
  child->assocChildren = next;
}

// Windows-specific.
// Collect all locations that contain absolute addresses, which need to be
// fixed by the loader if load-time relocation is needed.
// Only called when base relocation is enabled.
void SectionChunk::getBaserels(std::vector<Baserel> *res) {
  COFFLinkerContext &ctx = file->symtab.ctx;
  ArrayRef<uint8_t> contents = hasData ? getContents() : ArrayRef<uint8_t>();
  for (const coff_relocation &rel : getRelocs()) {
    if (ctx.target->isMetadataRelocation(rel) ||
        ctx.target->isAddendRelocation(rel))
      continue;
    auto *target =
        dyn_cast_or_null<Defined>(file->getSymbol(rel.SymbolTableIndex));
    if (!target || isa<DefinedAbsolute>(target))
      continue;
    std::optional<uint16_t> relocationValue;
    if (rel.VirtualAddress + sizeof(uint16_t) <= contents.size())
      relocationValue = read16le(contents.data() + rel.VirtualAddress);
    SmallVector<BaserelInfo, 2> baserels;
    ctx.target->appendBaserels(*this, rel, target->getRVA(), relocationValue,
                               baserels);
    for (const BaserelInfo &br : baserels)
      res->emplace_back(rva + br.offset, br.type, br.extra, br.extra2);
  }

  // Insert a 64-bit relocation for CHPEMetadataPointer in the native load
  // config of a hybrid ARM64X image. Its value will be set in prepareLoadConfig
  // to match the value in the EC load config, which is expected to be
  // a relocatable pointer to the __chpe_metadata symbol.
  if (ctx.config.machine == ARM64X && ctx.hybridSymtab->loadConfigSym &&
      ctx.hybridSymtab->loadConfigSym->getChunk() == this &&
      ctx.symtab.loadConfigSym &&
      ctx.hybridSymtab->loadConfigSize >=
          offsetof(coff_load_configuration64, CHPEMetadataPointer) +
              sizeof(coff_load_configuration64::CHPEMetadataPointer))
    res->emplace_back(
        ctx.hybridSymtab->loadConfigSym->getRVA() +
            offsetof(coff_load_configuration64, CHPEMetadataPointer),
        IMAGE_REL_BASED_DIR64);
}

// MinGW specific.
// Check whether a static relocation of type Type can be deferred and
// handled at runtime as a pseudo relocation (for references to a module
// local variable, which turned out to actually need to be imported from
// another DLL) This returns the size the relocation is supposed to update,
// in bits, or 0 if the relocation cannot be handled as a runtime pseudo
// relocation.
static int getRuntimePseudoRelocSize(uint16_t type, Triple::ArchType arch) {
  // Relocations that either contain an absolute address, or a plain
  // relative offset, since the runtime pseudo reloc implementation
  // adds 8/16/32/64 bit values to a memory address.
  //
  // Given a pseudo relocation entry,
  //
  // typedef struct {
  //   DWORD sym;
  //   DWORD target;
  //   DWORD flags;
  // } runtime_pseudo_reloc_item_v2;
  //
  // the runtime relocation performs this adjustment:
  //     *(base + .target) += *(base + .sym) - (base + .sym)
  //
  // This works for both absolute addresses (IMAGE_REL_*_ADDR32/64,
  // IMAGE_REL_I386_DIR32, where the memory location initially contains
  // the address of the IAT slot, and for relative addresses (IMAGE_REL*_REL32),
  // where the memory location originally contains the relative offset to the
  // IAT slot.
  //
  // This requires the target address to be writable, either directly out of
  // the image, or temporarily changed at runtime with VirtualProtect.
  // Since this only operates on direct address values, it doesn't work for
  // ARM/ARM64 relocations, other than the plain ADDR32/ADDR64 relocations.
  switch (arch) {
  case Triple::x86_64:
    switch (type) {
    case IMAGE_REL_AMD64_ADDR64:
      return 64;
    case IMAGE_REL_AMD64_ADDR32:
    case IMAGE_REL_AMD64_REL32:
    case IMAGE_REL_AMD64_REL32_1:
    case IMAGE_REL_AMD64_REL32_2:
    case IMAGE_REL_AMD64_REL32_3:
    case IMAGE_REL_AMD64_REL32_4:
    case IMAGE_REL_AMD64_REL32_5:
      return 32;
    default:
      return 0;
    }
  case Triple::x86:
    switch (type) {
    case IMAGE_REL_I386_DIR32:
    case IMAGE_REL_I386_REL32:
      return 32;
    default:
      return 0;
    }
  case Triple::thumb:
    switch (type) {
    case IMAGE_REL_ARM_ADDR32:
      return 32;
    default:
      return 0;
    }
  case Triple::mipsel:
    switch (type) {
    case IMAGE_REL_MIPS_REFWORD:
    case IMAGE_REL_MIPS_REFWORDNB:
      return 32;
    default:
      return 0;
    }
  case Triple::ppcle:
    switch (type & IMAGE_REL_PPC_TYPEMASK) {
    case IMAGE_REL_PPC_ADDR64:
      return 64;
    case IMAGE_REL_PPC_ADDR32:
    case IMAGE_REL_PPC_ADDR32NB:
      return 32;
    default:
      return 0;
    }
  case Triple::aarch64:
    switch (type) {
    case IMAGE_REL_ARM64_ADDR64:
      return 64;
    case IMAGE_REL_ARM64_ADDR32:
      return 32;
    default:
      return 0;
    }
  case Triple::ia64:
    switch (type) {
    case IMAGE_REL_IA64_DIR64:
      return 64;
    case IMAGE_REL_IA64_DIR32:
    case IMAGE_REL_IA64_DIR32NB:
    case IMAGE_REL_IA64_GPREL32:
      return 32;
    default:
      return 0;
    }
  case Triple::riscv64:
    switch (type) {
    case IMAGE_REL_RISCV64_ADDR64:
      return 64;
    case IMAGE_REL_RISCV64_ADDR32:
    case IMAGE_REL_RISCV64_REL32:
      return 32;
    default:
      return 0;
    }
  default:
    llvm_unreachable("unknown machine type");
  }
}

// MinGW specific.
// Append information to the provided vector about all relocations that
// need to be handled at runtime as runtime pseudo relocations (references
// to a module local variable, which turned out to actually need to be
// imported from another DLL).
void SectionChunk::getRuntimePseudoRelocs(
    std::vector<RuntimePseudoReloc> &res) {
  for (const coff_relocation &rel : getRelocs()) {
    if (file->symtab.ctx.target->isMetadataRelocation(rel) ||
        file->symtab.ctx.target->isAddendRelocation(rel))
      continue;
    auto *target =
        dyn_cast_or_null<Defined>(file->getSymbol(rel.SymbolTableIndex));
    if (!target || !target->isRuntimePseudoReloc)
      continue;
    // If the target doesn't have a chunk allocated, it may be a
    // DefinedImportData symbol which ended up unnecessary after GC.
    // Normally we wouldn't eliminate section chunks that are referenced, but
    // references within DWARF sections don't count for keeping section chunks
    // alive. Thus such dangling references in DWARF sections are expected.
    if (!target->getChunk())
      continue;
    int sizeInBits = getRuntimePseudoRelocSize(rel.Type, getArch());
    if (sizeInBits == 0) {
      error("unable to automatically import from " + target->getName() +
            " with relocation type " +
            file->getCOFFObj()->getRelocationTypeName(rel.Type) + " in " +
            toString(file));
      continue;
    }
    int addressSizeInBits = file->symtab.ctx.config.is64() ? 64 : 32;
    if (sizeInBits < addressSizeInBits) {
      warn("runtime pseudo relocation in " + toString(file) + " against " +
           "symbol " + target->getName() + " is too narrow (only " +
           Twine(sizeInBits) + " bits wide); this can fail at runtime " +
           "depending on memory layout");
    }
    // sizeInBits is used to initialize the Flags field; currently no
    // other flags are defined.
    res.emplace_back(target, this, rel.VirtualAddress, sizeInBits);
  }
}

bool SectionChunk::isCOMDAT() const {
  return header->Characteristics & IMAGE_SCN_LNK_COMDAT;
}

void SectionChunk::printDiscardedMessage() const {
  // Removed by dead-stripping. If it's removed by ICF, ICF already
  // printed out the name, so don't repeat that here.
  if (sym && this == repl)
    log("Discarded " + sym->getName());
}

StringRef SectionChunk::getDebugName() const {
  if (sym)
    return sym->getName();
  return "";
}

ArrayRef<uint8_t> SectionChunk::getContents() const {
  ArrayRef<uint8_t> a;
  cantFail(file->getCOFFObj()->getSectionContents(header, a));
  return a;
}

ArrayRef<uint8_t> SectionChunk::consumeDebugMagic() {
  assert(isCodeView());
  return consumeDebugMagic(getContents(), getSectionName());
}

ArrayRef<uint8_t> SectionChunk::consumeDebugMagic(ArrayRef<uint8_t> data,
                                                  StringRef sectionName) {
  if (data.empty())
    return {};

  // First 4 bytes are section magic.
  if (data.size() < 4)
    fatal("the section is too short: " + sectionName);

  if (!sectionName.starts_with(".debug$"))
    fatal("invalid section: " + sectionName);

  uint32_t magic = support::endian::read32le(data.data());
  uint32_t expectedMagic = sectionName == ".debug$H"
                               ? DEBUG_HASHES_SECTION_MAGIC
                               : DEBUG_SECTION_MAGIC;
  if (magic != expectedMagic) {
    warn("ignoring section " + sectionName + " with unrecognized magic 0x" +
         utohexstr(magic));
    return {};
  }
  return data.slice(4);
}

SectionChunk *SectionChunk::findByName(ArrayRef<SectionChunk *> sections,
                                       StringRef name) {
  for (SectionChunk *c : sections)
    if (c->getSectionName() == name)
      return c;
  return nullptr;
}

void SectionChunk::replace(SectionChunk *other) {
  p2Align = std::max(p2Align, other->p2Align);
  other->repl = repl;
  other->live = false;
}

uint32_t SectionChunk::getSectionNumber() const {
  DataRefImpl r;
  r.p = reinterpret_cast<uintptr_t>(header);
  SectionRef s(r, file->getCOFFObj());
  return s.getIndex() + 1;
}

CommonChunk::CommonChunk(COFFLinkerContext &ctx, const COFFSymbolRef s)
    : live(false), ctx(ctx), sym(s) {
  // The value of a common symbol is its size. Align all common symbols smaller
  // than 32 bytes naturally, i.e. round the size up to the next power of two.
  // This is what MSVC link.exe does.
  setAlignment(std::min(32U, uint32_t(PowerOf2Ceil(sym.getValue()))));
  hasData = false;
}

bool CommonChunk::isAlphaSmallData() const {
  return isAnyAlpha(ctx.config.machine) &&
         ctx.config.alphaGpSize != 0 && sym.getValue() <= ctx.config.alphaGpSize;
}

bool CommonChunk::isIA64SmallData() const {
  return ctx.config.machine == IMAGE_FILE_MACHINE_IA64 && sym.getValue() <= 8;
}

StringRef CommonChunk::getSectionName() const {
  return (isAlphaSmallData() || isIA64SmallData()) ? ".sdata" : ".bss";
}

uint32_t CommonChunk::getOutputCharacteristics() const {
  if (isIA64SmallData())
    return IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ |
           IMAGE_SCN_MEM_WRITE;
  uint32_t flags = IMAGE_SCN_CNT_UNINITIALIZED_DATA | IMAGE_SCN_MEM_READ |
                   IMAGE_SCN_MEM_WRITE;
  if (isAlphaSmallData())
    flags |= IMAGE_SCN_GPREL;
  return flags;
}

void StringChunk::writeTo(uint8_t *buf) const {
  memcpy(buf, str.data(), str.size());
  buf[str.size()] = '\0';
}

ImportThunkChunk::ImportThunkChunk(COFFLinkerContext &ctx, Defined *s)
    : NonSectionCodeChunk(ImportThunkKind), live(!ctx.config.doGC),
      impSymbol(s), ctx(ctx) {}

ImportThunkChunkX64::ImportThunkChunkX64(COFFLinkerContext &ctx, Defined *s)
    : ImportThunkChunk(ctx, s) {
  // Intel Optimization Manual says that all branch targets
  // should be 16-byte aligned. MSVC linker does this too.
  setAlignment(16);
}

static constexpr uint32_t importThunkOperandOffset = 2;

void ImportThunkChunkX64::writeTo(uint8_t *buf) const {
  memcpy(buf, importThunkX86, sizeof(importThunkX86));
  // The first two bytes is a JMP instruction. Fill its operand.
  write32le(buf + importThunkOperandOffset,
            impSymbol->getRVA() - rva - getSize());
}

void ImportThunkChunkX64::getFixups(const COFFLinkerContext &linkerCtx,
                                    std::vector<pdb::FixupRecord> &out) const {
  uint16_t flags =
      isArm64EC(linkerCtx.config.machine) ? pdb::FixupRecord::Guest : 0;
  out.push_back({IMAGE_REL_AMD64_REL32, flags,
                 getRVA() + importThunkOperandOffset,
                 static_cast<uint32_t>(impSymbol->getRVA())});
}

void ImportThunkChunkX86::getBaserels(std::vector<Baserel> *res) {
  res->emplace_back(getRVA() + importThunkOperandOffset, ctx.config.machine);
}

void ImportThunkChunkX86::writeTo(uint8_t *buf) const {
  memcpy(buf, importThunkX86, sizeof(importThunkX86));
  // The first two bytes is a JMP instruction. Fill its operand.
  write32le(buf + importThunkOperandOffset,
            impSymbol->getRVA() + ctx.config.imageBase);
}

void ImportThunkChunkX86::getFixups(const COFFLinkerContext &,
                                    std::vector<pdb::FixupRecord> &out) const {
  out.emplace_back(IMAGE_REL_I386_DIR32, 0, getRVA() + importThunkOperandOffset,
                   static_cast<uint32_t>(impSymbol->getRVA()));
}

void ImportThunkChunkARM::getBaserels(std::vector<Baserel> *res) {
  res->emplace_back(getRVA(), IMAGE_REL_BASED_ARM_MOV32T);
}

void ImportThunkChunkARM::writeTo(uint8_t *buf) const {
  memcpy(buf, importThunkARM, sizeof(importThunkARM));
  // Fix mov.w and mov.t operands.
  applyMOV32T(buf, impSymbol->getRVA() + ctx.config.imageBase);
}

void ImportThunkChunkAlpha::getBaserels(std::vector<Baserel> *res) {
  uint32_t va = impSymbol->getRVA() + ctx.config.imageBase;
  res->emplace_back(rva + 0, IMAGE_REL_BASED_HIGHADJ, va & 0xffff);
  res->emplace_back(rva + 4, IMAGE_REL_BASED_LOW);
}

void ImportThunkChunkAlpha::writeTo(uint8_t *buf) const {
  uint32_t va = impSymbol->getRVA() + ctx.config.imageBase;
  uint16_t hi = ((va + 0x8000) >> 16) & 0xffff;
  uint16_t lo = va & 0xffff;
  write32le(buf + 0, 0x277f0000 | hi); // ldah $27, hi(IAT)($31)
  write32le(buf + 4, 0xa37b0000 | lo); // ldl  $27, lo(IAT)($27)
  write32le(buf + 8, 0x6bfb0000);      // jmp  $31, ($27), 0
}

void ImportThunkChunkAlpha64::getBaserels(std::vector<Baserel> *res) {
  res->emplace_back(rva + 16, IMAGE_REL_BASED_DIR64);
}

void ImportThunkChunkAlpha64::writeTo(uint8_t *buf) const {
  uint64_t va = impSymbol->getRVA() + ctx.config.imageBase;
  write32le(buf + 0, 0xc3600000);  // br   $27, .+4
  write32le(buf + 4, 0xa77b000c);  // ldq  $27, 12($27)
  write32le(buf + 8, 0xa77b0000);  // ldq  $27, 0($27)
  write32le(buf + 12, 0x6bfb0000); // jmp  $31, ($27), 0
  write64le(buf + 16, va);
}

int64_t SectionChunk::getAlphaBranchAddend(const coff_relocation &rel) const {
  assert(isAnyAlpha(getMachine()));
  assert(rel.Type == IMAGE_REL_ALPHA_BRADDR);
  ArrayRef<uint8_t> contents = getContents();
  assert(contents.size() >= sizeof(uint32_t) &&
         rel.VirtualAddress <= contents.size() - sizeof(uint32_t));
  uint32_t inst = read32le(contents.data() + rel.VirtualAddress);
  return SignExtend64<21>(inst & 0x1fffff) * 4;
}

void ImportThunkChunkMIPS::getBaserels(std::vector<Baserel> *res) {
  uint32_t va = impSymbol->getRVA() + ctx.config.imageBase;
  res->emplace_back(rva, IMAGE_REL_BASED_HIGHADJ, va & 0xffff);
  res->emplace_back(rva + 4, IMAGE_REL_BASED_LOW);
}

void ImportThunkChunkMIPS::writeTo(uint8_t *buf) const {
  uint32_t va = impSymbol->getRVA() + ctx.config.imageBase;
  write32le(buf + 0, 0x3c080000 | (((va + 0x8000) >> 16) & 0xffff)); // lui $t0, %hi(__imp)
  write32le(buf + 4, 0x8d080000 | (va & 0xffff));                    // lw  $t0, %lo(__imp)($t0)
  write32le(buf + 8, 0x01000008);                                    // jr  $t0
  write32le(buf + 12, 0x00000000);                                   // nop
}

int64_t SectionChunk::getMipsJmpAddrAddend(const coff_relocation &rel) const {
  assert(getMachine() == IMAGE_FILE_MACHINE_R4000);
  assert(rel.Type == IMAGE_REL_MIPS_JMPADDR);
  ArrayRef<uint8_t> contents = getContents();
  assert(contents.size() >= sizeof(uint32_t) &&
         rel.VirtualAddress <= contents.size() - sizeof(uint32_t));
  uint32_t inst = read32le(contents.data() + rel.VirtualAddress);
  return int64_t(inst & 0x03ffffff) * 4;
}

static uint32_t readPPC32Chunk(const uint8_t *off, bool isLE) {
  return isLE ? read32le(off) : read32be(off);
}

int64_t SectionChunk::getPPCBranchAddend(const coff_relocation &rel) const {
  assert(getMachine() == IMAGE_FILE_MACHINE_POWERPC);
  assert((rel.Type & IMAGE_REL_PPC_TYPEMASK) == IMAGE_REL_PPC_REL24);
  ArrayRef<uint8_t> contents = getContents();
  assert(contents.size() >= sizeof(uint32_t) &&
         rel.VirtualAddress <= contents.size() - sizeof(uint32_t));
  bool isLE = getArch() == Triple::ppcle;
  int64_t encoded = SignExtend64<26>(
      readPPC32Chunk(contents.data() + rel.VirtualAddress, isLE) & 0x03fffffc);
  return encoded + rel.VirtualAddress;
}

int64_t SectionChunk::getIA64BranchAddend(
    const coff_relocation &rel, ArrayRef<coff_relocation> relocs) const {
  assert(getMachine() == IMAGE_FILE_MACHINE_IA64);
  assert(rel.Type == IMAGE_REL_IA64_PCREL21B ||
         rel.Type == IMAGE_REL_IA64_PCREL21M ||
         rel.Type == IMAGE_REL_IA64_PCREL21F);
  uint32_t slot = rel.VirtualAddress & 0xFU;
  uint32_t bundleOff = rel.VirtualAddress & ~0xFU;
  int64_t inlineDisp = 0;
  ArrayRef<uint8_t> contents = getContents();
  if (slot <= 2U && uint64_t(bundleOff) + 16 <= contents.size()) {
    uint8_t tmpl = 0;
    uint64_t slots[3] = {0, 0, 0};
    unpackIA64Bundle(contents.data() + bundleOff, tmpl, slots[0], slots[1],
                     slots[2]);
    if (rel.Type == IMAGE_REL_IA64_PCREL21M)
      inlineDisp = readIA64PCRel21M(slots[slot]);
    else if (rel.Type == IMAGE_REL_IA64_PCREL21F)
      inlineDisp = readIA64PCRel21F(slots[slot]);
    else
      inlineDisp = readIA64PCRel21B(slots[slot]);
  }
  return inlineDisp + getIA64TrailingAddend(relocs, rel);
}

int64_t SectionChunk::getRISCVBranchAddend(const coff_relocation &rel) const {
  assert(getMachine() == RISCV64);
  assert(rel.Type == IMAGE_REL_RISCV64_JAL20);
  ArrayRef<uint8_t> contents = getContents();
  assert(contents.size() >= sizeof(uint32_t) &&
         rel.VirtualAddress <= contents.size() - sizeof(uint32_t));
  return readRISCVJalImm(contents.data() + rel.VirtualAddress);
}

void ImportThunkChunkPPC::getBaserels(std::vector<Baserel> *res) {
  uint32_t va = impSymbol->getRVA() + ctx.config.imageBase;
  res->emplace_back(rva, IMAGE_REL_BASED_HIGHADJ, va & 0xffff);
  res->emplace_back(rva + 4, IMAGE_REL_BASED_LOW);
}

void ImportThunkChunkPPC::writeTo(uint8_t *buf) const {
  uint32_t va = impSymbol->getRVA() + ctx.config.imageBase;
  for (size_t i = 0; i != std::size(importThunkPPC); ++i)
    writePPC32(buf + i * 4, importThunkPPC[i], true);
  applyPPCImm16(buf, (va + 0x8000) >> 16, true);
  applyPPCImm16(buf + 4, va & 0xffff, true);
}

void ImportThunkPDataChunkPPC::getBaserels(std::vector<Baserel> *res) {
  // BeginAddress (+0), EndAddress (+4), and PrologEndAddress (+16) are
  // absolute VAs; ExceptionHandler (+8, 0) and HandlerData (+12, 3) are
  // constants and must not receive base relocations.
  res->emplace_back(rva + 0, IMAGE_REL_BASED_HIGHLOW);
  res->emplace_back(rva + 4, IMAGE_REL_BASED_HIGHLOW);
  res->emplace_back(rva + 16, IMAGE_REL_BASED_HIGHLOW);
}

void ImportThunkPDataChunkPPC::writeTo(uint8_t *buf) const {
  uint32_t begin =
      static_cast<uint32_t>(thunk->getRVA() + ctx.config.imageBase);
  write32le(buf + 0, begin);
  write32le(buf + 4, begin + static_cast<uint32_t>(thunk->getSize()));
  write32le(buf + 8, 0);
  write32le(buf + 12, 3);
  write32le(buf + 16, (begin + 16) | 1);
}

void ImportDescriptorChunkPPC::getBaserels(std::vector<Baserel> *res) {
  uint32_t va = impSymbol->getRVA() + ctx.config.imageBase;
  res->emplace_back(rva, IMAGE_REL_BASED_HIGHLOW);
  if (isa_and_nonnull<Defined>(ctx.symtab.find(".toc")))
    res->emplace_back(rva + 4, IMAGE_REL_BASED_HIGHLOW);
  res->emplace_back(rva + 8, IMAGE_REL_BASED_HIGHADJ, va & 0xffff);
  res->emplace_back(rva + 12, IMAGE_REL_BASED_LOW);
}

void ImportDescriptorChunkPPC::writeTo(uint8_t *buf) const {
  write32le(buf, rva + 8 + ctx.config.imageBase);
  uint64_t toc = 0;
  if (auto *d = dyn_cast_or_null<Defined>(ctx.symtab.find(".toc")))
    toc = d->getRVA() + ctx.config.imageBase;
  write32le(buf + 4, toc);
  uint32_t va = impSymbol->getRVA() + ctx.config.imageBase;
  for (size_t i = 0; i != std::size(importDescriptorThunkPPC); ++i)
    writePPC32(buf + 8 + i * 4, importDescriptorThunkPPC[i], true);
  applyPPCImm16(buf + 8, (va + 0x8000) >> 16, true);
  applyPPCImm16(buf + 12, va & 0xffff, true);
}

void ImportThunkChunkIA64::writeTo(uint8_t *buf) const {
  if (!ctx.ia64GlobalPointerRVA) {
    error("IA-64 import thunk without global pointer");
    return;
  }
  int64_t delta = static_cast<int64_t>(impSymbol->getRVA()) -
                  static_cast<int64_t>(*ctx.ia64GlobalPointerRVA);
  if (!isInt<22>(delta)) {
    error("IA-64 import thunk GP-relative offset out of range for " +
          impSymbol->getName());
    return;
  }
  // Standard Windows IA-64 import thunk (3 bundles = 48 bytes):
  //   { .m;mi  addl r2 = @gprel(__imp_sym), gp ;; ld8 r2 = [r2]; nop.i 0 ;; }
  //   { .m;mi  ld8 r3 = [r2], 8 ;; ld8 gp = [r2]; mov b6 = r3 ;; }
  //   { .mib   nop.m 0; nop.i 0; br.cond.sptk.few b6 ;; }
  uint64_t addlR2 =
      patchIA64Imm22((9ULL << 37) | (1ULL << 20) | (2ULL << 6),
                     static_cast<uint64_t>(delta));
  packIA64Bundle(buf + 0, 0x0B, addlR2, 0x080c0200080ULL, IA64NopI);
  packIA64Bundle(buf + 16, 0x0B, 0x0a0c02100c0ULL, 0x080c0200040ULL,
                 0x00e00106180ULL);
  packIA64Bundle(buf + 32, 0x11, IA64NopM, IA64NopI, 0x0010000c000ULL);
}

void ImportPlabelChunkIA64::getBaserels(std::vector<Baserel> *res) {
  res->emplace_back(rva, IMAGE_REL_BASED_DIR64);
  if (ctx.ia64GpSym || ctx.ia64GlobalPointerRVA)
    res->emplace_back(rva + 8, IMAGE_REL_BASED_DIR64);
}

void ImportPlabelChunkIA64::writeTo(uint8_t *buf) const {
  write64le(buf + 0, codeThunk->getRVA() + ctx.config.imageBase);
  uint64_t gpVA = 0;
  if (ctx.ia64GlobalPointerRVA)
    gpVA = *ctx.ia64GlobalPointerRVA + ctx.config.imageBase;
  else if (ctx.ia64GpSym)
    gpVA = ctx.ia64GpSym->getRVA() + ctx.config.imageBase;
  write64le(buf + 8, gpVA);
}

void IA64LtoffChunk::getBaserels(std::vector<Baserel> *res) {
  if (!isa<DefinedAbsolute>(sym))
    res->emplace_back(rva, IMAGE_REL_BASED_DIR64);
}

void IA64LtoffChunk::writeTo(uint8_t *buf) const {
  uint64_t val = 0;
  if (auto *abs = dyn_cast<DefinedAbsolute>(sym))
    val = abs->getVA() + static_cast<uint64_t>(addend);
  else
    val = sym->getRVA() + ctx.config.imageBase + static_cast<uint64_t>(addend);
  write64le(buf, val);
}

void PPCTocChunk::getBaserels(std::vector<Baserel> *res) {
  for (size_t i = 0, e = entries.size(); i != e; ++i)
    if (!isa<DefinedAbsolute>(entries[i]))
      res->emplace_back(rva + i * sizeof(uint32_t), IMAGE_REL_BASED_HIGHLOW);
}

void PPCTocChunk::writeTo(uint8_t *buf) const {
  if (entries.empty()) {
    if (keepNonEmpty)
      write32le(buf, 0);
    return;
  }
  for (size_t i = 0, e = entries.size(); i != e; ++i) {
    uint32_t val;
    if (auto *abs = dyn_cast<DefinedAbsolute>(entries[i]))
      val = static_cast<uint32_t>(abs->getVA());
    else
      val = static_cast<uint32_t>(entries[i]->getRVA() + ctx.config.imageBase);
    write32le(buf + i * sizeof(uint32_t), val);
  }
}

void ImportThunkChunkARM64::writeTo(uint8_t *buf) const {
  int64_t off = impSymbol->getRVA() & 0xfff;
  memcpy(buf, importThunkARM64, sizeof(importThunkARM64));
  applyArm64Addr(buf, impSymbol->getRVA(), rva, 12);
  applyArm64Ldr(buf + 4, off);
}

void ImportThunkChunkARM64::getFixups(
    const COFFLinkerContext &, std::vector<pdb::FixupRecord> &out) const {
  uint32_t targetRVA = static_cast<uint32_t>(impSymbol->getRVA());
  out.push_back({IMAGE_REL_ARM64_PAGEBASE_REL21, 0, getRVA(), targetRVA});
  out.push_back({IMAGE_REL_ARM64_PAGEOFFSET_12L, 0, getRVA() + 4, targetRVA});
}

void ImportThunkChunkRISCV64::writeTo(uint8_t *buf) const {
  int64_t delta =
      static_cast<int64_t>(impSymbol->getRVA()) - static_cast<int64_t>(rva);
  if (!isInt<32>(delta + 0x800LL)) {
    error("RISC-V import thunk out of range");
    return;
  }
  write32le(buf + 0, 0x00000e17u); // auipc t3, 0
  write32le(buf + 4, 0x000e3e03u); // ld    t3, 0(t3)
  write32le(buf + 8, 0x000e0067u); // jr    t3
  applyRISCVPCRel32I(buf, delta);
}

void ImportThunkChunkRISCV64::getFixups(
    const COFFLinkerContext &, std::vector<pdb::FixupRecord> &out) const {
  uint32_t targetRVA = static_cast<uint32_t>(impSymbol->getRVA());
  out.push_back({IMAGE_REL_RISCV64_PCREL32_I, 0, getRVA(), targetRVA});
}

// A Thumb2, PIC, non-interworking range extension thunk (Thumb -> Thumb).
const uint8_t armThunk[] = {
    0x40, 0xf2, 0x00, 0x0c, // P:  movw ip,:lower16:S - (P + (L1-P) + 4)
    0xc0, 0xf2, 0x00, 0x0c, //     movt ip,:upper16:S - (P + (L1-P) + 4)
    0xe7, 0x44,             // L1: add  pc, ip
};

// A Thumb2, PIC, interworking range extension thunk (Thumb -> ARM).
const uint8_t armInterworkingThunk[] = {
    0x40, 0xf2, 0x00, 0x0c, // P:  movw ip,:lower16:S - (P + (L1-P) + 4)
    0xc0, 0xf2, 0x00, 0x0c, //     movt ip,:upper16:S - (P + (L1-P) + 4)
    0xfc, 0x44,             // L1: add  ip, pc
    0x60, 0x47,             //     bx   ip
};

size_t RangeExtensionThunkARM::getSize() const {
  assert(ctx.config.machine == ARMNT);
  (void)&ctx;
  return isARMThumbTarget(target) ? sizeof(armThunk)
                                  : sizeof(armInterworkingThunk);
}

void RangeExtensionThunkARM::writeTo(uint8_t *buf) const {
  assert(ctx.config.machine == ARMNT);
  uint64_t targetRVA = static_cast<uint32_t>(target->getRVA() + addend);
  uint64_t offset = targetRVA - rva - 12;
  if (isARMThumbTarget(target)) {
    memcpy(buf, armThunk, sizeof(armThunk));
  } else {
    memcpy(buf, armInterworkingThunk, sizeof(armInterworkingThunk));
  }
  applyMOV32T(buf, uint32_t(offset));
}

void RangeExtensionThunkAlpha::getBaserels(std::vector<Baserel> *res) {
  uint32_t destination =
      static_cast<uint32_t>(ctx.config.imageBase + target->getRVA() + addend);
  res->emplace_back(rva + 0, IMAGE_REL_BASED_HIGHADJ, destination & 0xffff);
  res->emplace_back(rva + 4, IMAGE_REL_BASED_LOW);
}

void RangeExtensionThunkAlpha::writeTo(uint8_t *buf) const {
  int64_t destinationRVA = int64_t(target->getRVA()) + addend;
  if (destinationRVA < 0 || (destinationRVA & 3))
    error("Alpha range-extension thunk target is invalid or misaligned");
  uint32_t destination =
      static_cast<uint32_t>(ctx.config.imageBase + destinationRVA);
  uint16_t hi = ((destination + 0x8000) >> 16) & 0xffff;
  uint16_t lo = destination & 0xffff;
  write32le(buf + 0, 0x279f0000 | hi); // ldah $28, hi(Target)($31)
  write32le(buf + 4, 0x239c0000 | lo); // lda  $28, lo(Target)($28)
  write32le(buf + 8, 0x6bfc0000);      // jmp  $31, ($28), 0
  write32le(buf + 12, 0x2ffe0000);     // unop
}

void RangeExtensionThunkAlpha64::getBaserels(std::vector<Baserel> *res) {
  res->emplace_back(rva + 16, IMAGE_REL_BASED_DIR64);
}

void RangeExtensionThunkAlpha64::writeTo(uint8_t *buf) const {
  int64_t destinationRVA = int64_t(target->getRVA()) + addend;
  if (destinationRVA < 0 || (destinationRVA & 3))
    error("Alpha64 range-extension thunk target is invalid or misaligned");
  uint64_t destination = ctx.config.imageBase + destinationRVA;
  write32le(buf + 0, 0xc3800000);  // br   $28, .+4
  write32le(buf + 4, 0xa79c000c);  // ldq  $28, 12($28)
  write32le(buf + 8, 0x6bfc0000);  // jmp  $31, ($28), 0
  write32le(buf + 12, 0x2ffe0000); // unop
  write64le(buf + 16, destination);
}

size_t RangeExtensionThunkMIPS::getSize() const { return 16; }

static uint32_t getMipsThunkDestination(const COFFLinkerContext &ctx,
                                        Defined *target, int64_t addend) {
  uint32_t destinationRVA = static_cast<uint32_t>(target->getRVA() + addend);
  uint64_t destination = ctx.config.imageBase + destinationRVA;
  if (!isUInt<32>(destination)) {
    error("MIPS range-extension thunk target does not fit in 32 bits");
    return 0;
  }
  if (destination & 3)
    error("MIPS range-extension thunk target is not four-byte aligned");
  return static_cast<uint32_t>(destination);
}

void RangeExtensionThunkMIPS::getBaserels(std::vector<Baserel> *res) {
  uint32_t destination = getMipsThunkDestination(ctx, target, addend);
  res->emplace_back(rva + 0, IMAGE_REL_BASED_HIGHADJ, destination & 0xffff);
  res->emplace_back(rva + 4, IMAGE_REL_BASED_LOW);
}

void RangeExtensionThunkMIPS::writeTo(uint8_t *buf) const {
  uint32_t destination = getMipsThunkDestination(ctx, target, addend);
  write32le(buf + 0, 0x3c010000 | (((destination + 0x8000) >> 16) & 0xffff));
  write32le(buf + 4, 0x24210000 | (destination & 0xffff));
  write32le(buf + 8, 0x00200008);
  write32le(buf + 12, 0x00000000);
}

size_t RangeExtensionThunkPPC::getSize() const { return 32; }

void RangeExtensionThunkPPC::writeTo(uint8_t *buf) const {
  auto ha = [](uint32_t v) -> uint16_t { return (v + 0x8000) >> 16; };
  auto lo = [](uint32_t v) -> uint16_t { return v; };

  uint32_t destination = target->getRVA() + addend;
  if (destination & 3)
    error("PowerPC range-extension thunk target is not four-byte aligned");
  uint32_t offset = destination - (rva + 8);
  writePPC32(buf + 0, 0x7c0802a6, true);               // mflr r0
  writePPC32(buf + 4, 0x429f0005, true);               // bcl 20,31,.+4
  writePPC32(buf + 8, 0x7d8802a6, true);               // mflr r12
  writePPC32(buf + 12, 0x3d8c0000 | ha(offset), true); // addis r12,r12,ha
  writePPC32(buf + 16, 0x398c0000 | lo(offset), true); // addi r12,r12,lo
  writePPC32(buf + 20, 0x7c0803a6, true);              // mtlr r0
  writePPC32(buf + 24, 0x7d8903a6, true);              // mtctr r12
  writePPC32(buf + 28, 0x4e800420, true);              // bctr
}

void RangeExtensionThunkIA64::writeTo(uint8_t *buf) const {
  int64_t disp =
      static_cast<int64_t>(target->getRVA()) + addend - static_cast<int64_t>(rva);
  if (disp & 0xF) {
    error("IA-64 range-extension thunk target is not 16-byte aligned");
    return;
  }
  uint64_t s1 = 0;
  uint64_t s2 = 0x18000001000ULL; // brl.cond.sptk.many
  uint64_t d60 = static_cast<uint64_t>(disp >> 4) & ((1ULL << 60) - 1);
  patchIA64PCRel60(s1, s2, d60);
  packIA64Bundle(buf, 0x05, IA64NopM, s1, s2);
}

void RangeExtensionThunkRISCV64::writeTo(uint8_t *buf) const {
  int64_t targetVA = static_cast<int64_t>(target->getRVA()) + addend;
  if (targetVA & 1) {
    error("RISC-V JAL20 relocation is not 2-byte aligned");
    return;
  }
  int64_t delta = targetVA - static_cast<int64_t>(rva);
  if (!isInt<32>(delta + 0x800LL)) {
    error("RISC-V range-extension thunk out of range");
    return;
  }
  write32le(buf + 0, 0x00000397u); // auipc t2, 0
  write32le(buf + 4, 0x00038393u); // addi  t2, t2, 0
  write32le(buf + 8, 0x00038067u); // jr    t2
  applyRISCVPCRel32I(buf, delta);
}

void RangeExtensionThunkRISCV64::getFixups(
    const COFFLinkerContext &, std::vector<pdb::FixupRecord> &out) const {
  uint32_t targetRVA = static_cast<uint32_t>(target->getRVA());
  out.push_back(
      {IMAGE_REL_RISCV64_PCREL32_I, pdb::FixupRecord::Code, getRVA(), targetRVA});
}

// A position independent ARM64 adrp+add thunk, with a maximum range of
// +/- 4 GB, which is enough for any PE-COFF.
const uint8_t arm64Thunk[] = {
    0x10, 0x00, 0x00, 0x90, // adrp x16, Dest
    0x10, 0x02, 0x00, 0x91, // add  x16, x16, :lo12:Dest
    0x00, 0x02, 0x1f, 0xd6, // br   x16
};

size_t RangeExtensionThunkARM64::getSize() const { return sizeof(arm64Thunk); }

void RangeExtensionThunkARM64::writeTo(uint8_t *buf) const {
  memcpy(buf, arm64Thunk, sizeof(arm64Thunk));
  applyArm64Addr(buf + 0, target->getRVA(), rva, 12);
  applyArm64Imm(buf + 4, target->getRVA() & 0xfff, 0);
}

void RangeExtensionThunkARM64::getFixups(
    const COFFLinkerContext &, std::vector<pdb::FixupRecord> &out) const {
  uint32_t targetRVA = static_cast<uint32_t>(target->getRVA());
  out.push_back({IMAGE_REL_ARM64_PAGEBASE_REL21, pdb::FixupRecord::Code,
                 getRVA(), targetRVA});
  out.push_back({IMAGE_REL_ARM64_PAGEOFFSET_12A, pdb::FixupRecord::Code,
                 getRVA() + 4, targetRVA});
}

void SameAddressThunkARM64EC::setDynamicRelocs(COFFLinkerContext &ctx) const {
  // Add ARM64X relocations replacing adrp/add instructions with a version using
  // the hybrid target.
  RangeExtensionThunkARM64 hybridView(ARM64EC, hybridTarget);
  uint8_t buf[sizeof(arm64Thunk)];
  hybridView.setRVA(rva);
  hybridView.writeTo(buf);
  uint32_t addrp = *reinterpret_cast<ulittle32_t *>(buf);
  uint32_t add = *reinterpret_cast<ulittle32_t *>(buf + sizeof(uint32_t));
  ctx.dynamicRelocs->set(this, addrp);
  ctx.dynamicRelocs->set(Arm64XRelocVal(this, sizeof(uint32_t)), add);
}

LocalImportChunk::LocalImportChunk(COFFLinkerContext &c, Defined *s)
    : sym(s), ctx(c) {
  setAlignment(ctx.config.wordsize);
}

void LocalImportChunk::getBaserels(std::vector<Baserel> *res) {
  res->emplace_back(getRVA(), ctx.config.machine);
}

size_t LocalImportChunk::getSize() const { return ctx.config.wordsize; }

void LocalImportChunk::writeTo(uint8_t *buf) const {
  if (ctx.config.is64()) {
    write64le(buf, sym->getRVA() + ctx.config.imageBase);
  } else {
    // A pointer to Thumb code must have the LSB set. Only code is adjusted:
    // dllimport of a locally defined variable is valid, and the pointer to such
    // a variable must stay unmodified.
    uint64_t rva = ctx.config.machine == ARMNT ? getARMTargetRVA(sym)
                                               : sym->getRVA();
    write32le(buf, rva + ctx.config.imageBase);
  }
}

uint16_t getAddr32NBRelocType(MachineTypes machine) {
  switch (machine) {
  case AMD64:
    return IMAGE_REL_AMD64_ADDR32NB;
  case I386:
    return IMAGE_REL_I386_DIR32NB;
  case ARM64:
  case ARM64EC:
  case ARM64X:
    return IMAGE_REL_ARM64_ADDR32NB;
  case ARMNT:
    return IMAGE_REL_ARM_ADDR32NB;
  case IMAGE_FILE_MACHINE_ALPHA:
  case IMAGE_FILE_MACHINE_ALPHA64:
    return IMAGE_REL_ALPHA_REFLONGNB;
  case IMAGE_FILE_MACHINE_R4000:
    return IMAGE_REL_MIPS_REFWORDNB;
  case IMAGE_FILE_MACHINE_POWERPC:
  case IMAGE_FILE_MACHINE_POWERPCFP:
    return IMAGE_REL_PPC_ADDR32NB;
  case IMAGE_FILE_MACHINE_IA64:
    return IMAGE_REL_IA64_DIR32NB;
  case RISCV64:
    return IMAGE_REL_RISCV64_ADDR32NB;
  default:
    llvm_unreachable("unsupported image machine");
  }
}

void RVATableChunk::getFixups(const COFFLinkerContext &ctx,
                              std::vector<pdb::FixupRecord> &out) const {
  std::vector<uint32_t> targets;
  targets.reserve(syms.size());
  for (const ChunkAndOffset &co : syms) {
    uint32_t rva = co.inputChunk->getRVA() + co.offset;
    if (setThumbBit && isARMThumbChunk(co.inputChunk))
      rva |= 1;
    targets.push_back(rva);
  }
  llvm::sort(targets);
  uint16_t type = getAddr32NBRelocType(ctx.config.machine);
  uint32_t siteRVA = getRVA();
  out.reserve(out.size() + targets.size());
  for (uint32_t target : targets) {
    out.push_back({type, pdb::FixupRecord::Function, siteRVA, target});
    siteRVA += sizeof(uint32_t);
  }
}

void RVATableChunk::writeTo(uint8_t *buf) const {
  ulittle32_t *begin = reinterpret_cast<ulittle32_t *>(buf);
  size_t cnt = 0;
  for (const ChunkAndOffset &co : syms) {
    uint32_t rva = co.inputChunk->getRVA() + co.offset;
    if (setThumbBit && isARMThumbChunk(co.inputChunk))
      rva |= 1;
    begin[cnt++] = rva;
  }
  llvm::sort(begin, begin + cnt);
  assert(std::unique(begin, begin + cnt) == begin + cnt &&
         "RVA tables should be de-duplicated");
}

void RVAFlagTableChunk::getFixups(const COFFLinkerContext &ctx,
                                  std::vector<pdb::FixupRecord> &out) const {
  std::vector<uint32_t> targets;
  targets.reserve(syms.size());
  for (const ChunkAndOffset &co : syms) {
    uint32_t rva = co.inputChunk->getRVA() + co.offset;
    if (setThumbBit && isARMThumbChunk(co.inputChunk))
      rva |= 1;
    targets.push_back(rva);
  }
  llvm::sort(targets);
  uint16_t type = getAddr32NBRelocType(ctx.config.machine);
  uint32_t siteRVA = getRVA();
  out.reserve(out.size() + targets.size());
  for (uint32_t target : targets) {
    out.push_back({type, pdb::FixupRecord::Function, siteRVA, target});
    siteRVA += 5;
  }
}

void RVAFlagTableChunk::writeTo(uint8_t *buf) const {
  struct RVAFlag {
    ulittle32_t rva;
    uint8_t flag;
  };
  static_assert(sizeof(RVAFlag) == 5, "unexpected RVAFlag size");
  auto flags =
      MutableArrayRef(reinterpret_cast<RVAFlag *>(buf), syms.size());
  for (auto t : zip(syms, flags)) {
    const auto &sym = std::get<0>(t);
    auto &flag = std::get<1>(t);
    uint32_t rva = sym.inputChunk->getRVA() + sym.offset;
    if (setThumbBit && isARMThumbChunk(sym.inputChunk))
      rva |= 1;
    flag.rva = rva;
    flag.flag = suppressedSyms.contains(sym) ? 1 : 0;
  }
  llvm::sort(flags,
             [](const RVAFlag &a, const RVAFlag &b) { return a.rva < b.rva; });
  assert(llvm::unique(flags, [](const RVAFlag &a,
                                const RVAFlag &b) { return a.rva == b.rva; }) ==
             flags.end() &&
         "RVA tables should be de-duplicated");
}

size_t ECCodeMapChunk::getSize() const {
  return map.size() * sizeof(chpe_range_entry);
}

void ECCodeMapChunk::writeTo(uint8_t *buf) const {
  auto table = reinterpret_cast<chpe_range_entry *>(buf);
  for (uint32_t i = 0; i < map.size(); i++) {
    const ECCodeMapEntry &entry = map[i];
    uint32_t start = entry.first->getRVA() & ~0xfff;
    table[i].StartOffset = start | entry.type;
    table[i].Length = entry.last->getRVA() + entry.last->getSize() - start;
  }
}

// MinGW specific, for the "automatic import of variables from DLLs" feature.
size_t PseudoRelocTableChunk::getSize() const {
  if (relocs.empty())
    return 0;
  return 12 + 12 * relocs.size();
}

// MinGW specific.
void PseudoRelocTableChunk::writeTo(uint8_t *buf) const {
  if (relocs.empty())
    return;

  ulittle32_t *table = reinterpret_cast<ulittle32_t *>(buf);
  // This is the list header, to signal the runtime pseudo relocation v2
  // format.
  table[0] = 0;
  table[1] = 0;
  table[2] = 1;

  size_t idx = 3;
  for (const RuntimePseudoReloc &rpr : relocs) {
    table[idx + 0] = rpr.sym->getRVA();
    table[idx + 1] = rpr.target->getRVA() + rpr.targetOffset;
    table[idx + 2] = rpr.flags;
    idx += 3;
  }
}

// Windows-specific. This class represents a block in .reloc section.
// The format is described here.
//
// On Windows, each DLL is linked against a fixed base address and
// usually loaded to that address. However, if there's already another
// DLL that overlaps, the loader has to relocate it. To do that, DLLs
// contain .reloc sections which contain offsets that need to be fixed
// up at runtime. If the loader finds that a DLL cannot be loaded to its
// desired base address, it loads it to somewhere else, and add <actual
// base address> - <desired base address> to each offset that is
// specified by the .reloc section. In ELF terms, .reloc sections
// contain relative relocations in REL format (as opposed to RELA.)
//
// This already significantly reduces the size of relocations compared
// to ELF .rel.dyn, but Windows does more to reduce it (probably because
// it was invented for PCs in the late '80s or early '90s.)  Offsets in
// .reloc are grouped by page where the page size is 12 bits, and
// offsets sharing the same page address are stored consecutively to
// represent them with less space. This is very similar to the page
// table which is grouped by (multiple stages of) pages.
//
// For example, let's say we have 0x00030, 0x00500, 0x00700, 0x00A00,
// 0x20004, and 0x20008 in a .reloc section for x64. The uppermost 4
// bits have a type IMAGE_REL_BASED_DIR64 or 0xA. In the section, they
// are represented like this:
//
//   0x00000  -- page address (4 bytes)
//   16       -- size of this block (4 bytes)
//     0xA030 -- entries (2 bytes each)
//     0xA500
//     0xA700
//     0xAA00
//   0x20000  -- page address (4 bytes)
//   12       -- size of this block (4 bytes)
//     0xA004 -- entries (2 bytes each)
//     0xA008
//
// Usually we have a lot of relocations for each page, so the number of
// bytes for one .reloc entry is close to 2 bytes on average.
BaserelChunk::BaserelChunk(uint32_t page, Baserel *begin, Baserel *end) {
  // Block header consists of 4 byte page RVA and 4 byte block size.
  // Most entries are 2 bytes; HIGHADJ takes 4 bytes and HIGH3ADJ takes 6 bytes.
  size_t numWords = 0;
  for (Baserel *i = begin; i != end; ++i) {
    ++numWords;
    if (i->type == IMAGE_REL_BASED_HIGHADJ)
      ++numWords;
    else if (i->type == IMAGE_REL_BASED_HIGH3ADJ)
      numWords += 2;
  }
  data.resize(alignTo(numWords * 2 + 8, 4));
  uint8_t *p = data.data();
  write32le(p, page);
  write32le(p + 4, data.size());
  p += 8;
  for (Baserel *i = begin; i != end; ++i) {
    write16le(p, (i->type << 12) | (i->rva - page));
    p += 2;
    if (i->type == IMAGE_REL_BASED_HIGHADJ) {
      write16le(p, i->extra);
      p += 2;
    } else if (i->type == IMAGE_REL_BASED_HIGH3ADJ) {
      write16le(p, i->extra);
      p += 2;
      write16le(p, i->extra2);
      p += 2;
    }
  }
}

void BaserelChunk::writeTo(uint8_t *buf) const {
  memcpy(buf, data.data(), data.size());
}

uint8_t Baserel::getDefaultType(llvm::COFF::MachineTypes machine) {
  return is64Bit(machine) ? IMAGE_REL_BASED_DIR64 : IMAGE_REL_BASED_HIGHLOW;
}

MergeChunk::MergeChunk(uint32_t alignment)
    : builder(StringTableBuilder::RAW, llvm::Align(alignment)) {
  setAlignment(alignment);
}

void MergeChunk::addSection(COFFLinkerContext &ctx, SectionChunk *c) {
  assert(isPowerOf2_32(c->getAlignment()));
  uint8_t p2Align = llvm::Log2_32(c->getAlignment());
  assert(p2Align < std::size(ctx.mergeChunkInstances));
  auto *&mc = ctx.mergeChunkInstances[p2Align];
  if (!mc)
    mc = make<MergeChunk>(c->getAlignment());
  mc->sections.push_back(c);
}

void MergeChunk::finalizeContents() {
  assert(!finalized && "should only finalize once");
  for (SectionChunk *c : sections)
    if (c->live)
      builder.add(toStringRef(c->getContents()));
  builder.finalize();
  finalized = true;
}

void MergeChunk::assignSubsectionRVAs() {
  for (SectionChunk *c : sections) {
    if (!c->live)
      continue;
    size_t off = builder.getOffset(toStringRef(c->getContents()));
    c->setRVA(rva + off);
  }
}

uint32_t MergeChunk::getOutputCharacteristics() const {
  return IMAGE_SCN_MEM_READ | IMAGE_SCN_CNT_INITIALIZED_DATA;
}

size_t MergeChunk::getSize() const {
  return builder.getSize();
}

void MergeChunk::writeTo(uint8_t *buf) const {
  builder.write(buf);
}

// MinGW specific.
size_t AbsolutePointerChunk::getSize() const {
  return symtab.ctx.config.wordsize;
}

void AbsolutePointerChunk::writeTo(uint8_t *buf) const {
  if (symtab.ctx.config.is64()) {
    write64le(buf, value);
  } else {
    write32le(buf, value);
  }
}

MachineTypes AbsolutePointerChunk::getMachine() const { return symtab.machine; }

void ECExportThunkChunk::writeTo(uint8_t *buf) const {
  memcpy(buf, ECExportThunkCode, sizeof(ECExportThunkCode));
  write32le(buf + 10, target->getRVA() - rva - 14);
}

size_t CHPECodeRangesChunk::getSize() const {
  return exportThunks.size() * sizeof(chpe_code_range_entry);
}

void CHPECodeRangesChunk::writeTo(uint8_t *buf) const {
  auto ranges = reinterpret_cast<chpe_code_range_entry *>(buf);

  for (uint32_t i = 0; i < exportThunks.size(); i++) {
    Chunk *thunk = exportThunks[i].first;
    uint32_t start = thunk->getRVA();
    ranges[i].StartRva = start;
    ranges[i].EndRva = start + thunk->getSize();
    ranges[i].EntryPoint = start;
  }
}

size_t CHPERedirectionChunk::getSize() const {
  // Add an extra +1 for a terminator entry.
  return (exportThunks.size() + 1) * sizeof(chpe_redirection_entry);
}

void CHPERedirectionChunk::writeTo(uint8_t *buf) const {
  auto entries = reinterpret_cast<chpe_redirection_entry *>(buf);

  for (uint32_t i = 0; i < exportThunks.size(); i++) {
    entries[i].Source = exportThunks[i].first->getRVA();
    entries[i].Destination = exportThunks[i].second->getRVA();
  }
}

ImportThunkChunkARM64EC::ImportThunkChunkARM64EC(ImportFile *file)
    : ImportThunkChunk(file->symtab.ctx, file->impSym), file(file) {}

size_t ImportThunkChunkARM64EC::getSize() const {
  if (!extended)
    return sizeof(importThunkARM64EC);
  // The last instruction is replaced with an inline range extension thunk.
  return sizeof(importThunkARM64EC) + sizeof(arm64Thunk) - sizeof(uint32_t);
}

void ImportThunkChunkARM64EC::writeTo(uint8_t *buf) const {
  memcpy(buf, importThunkARM64EC, sizeof(importThunkARM64EC));
  applyArm64Addr(buf, file->impSym->getRVA(), rva, 12);
  applyArm64Ldr(buf + 4, file->impSym->getRVA() & 0xfff);

  // The exit thunk may be missing. This can happen if the application only
  // references a function by its address (in which case the thunk is never
  // actually used, but is still required to fill the auxiliary IAT), or in
  // cases of hand-written assembly calling an imported ARM64EC function (where
  // the exit thunk is ignored by __icall_helper_arm64ec). In such cases, MSVC
  // link.exe uses 0 as the RVA.
  uint32_t exitThunkRVA = exitThunk ? exitThunk->getRVA() : 0;
  applyArm64Addr(buf + 8, exitThunkRVA, rva + 8, 12);
  applyArm64Imm(buf + 12, exitThunkRVA & 0xfff, 0);

  Defined *helper = cast<Defined>(file->symtab.ctx.config.arm64ECIcallHelper);
  if (extended) {
    // Replace last instruction with an inline range extension thunk.
    memcpy(buf + 16, arm64Thunk, sizeof(arm64Thunk));
    applyArm64Addr(buf + 16, helper->getRVA(), rva + 16, 12);
    applyArm64Imm(buf + 20, helper->getRVA() & 0xfff, 0);
  } else {
    applyArm64Branch26(buf + 16, helper->getRVA() - rva - 16);
  }
}

bool ImportThunkChunkARM64EC::verifyRanges() {
  if (extended)
    return true;
  auto helper = cast<Defined>(file->symtab.ctx.config.arm64ECIcallHelper);
  return isInt<28>(helper->getRVA() - rva - 16);
}

uint32_t ImportThunkChunkARM64EC::extendRanges() {
  if (extended || verifyRanges())
    return 0;
  extended = true;
  // The last instruction is replaced with an inline range extension thunk.
  return sizeof(arm64Thunk) - sizeof(uint32_t);
}

uint64_t Arm64XRelocVal::get() const {
  return (sym ? sym->getRVA() : 0) + (chunk ? chunk->getRVA() : 0) + value;
}

size_t Arm64XDynamicRelocEntry::getSize() const {
  switch (type) {
  case IMAGE_DVRT_ARM64X_FIXUP_TYPE_ZEROFILL:
    return sizeof(uint16_t); // Just a header.
  case IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE:
    return sizeof(uint16_t) + size; // A header and a payload.
  case IMAGE_DVRT_ARM64X_FIXUP_TYPE_DELTA:
    return 2 * sizeof(uint16_t); // A header and a delta.
  }
  llvm_unreachable("invalid type");
}

void Arm64XDynamicRelocEntry::writeTo(uint8_t *buf) const {
  auto out = reinterpret_cast<ulittle16_t *>(buf);
  *out = (offset.get() & 0xfff) | (type << 12);

  switch (type) {
  case IMAGE_DVRT_ARM64X_FIXUP_TYPE_ZEROFILL:
    *out |= ((bit_width(size) - 1) << 14); // Encode the size.
    break;
  case IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE:
    *out |= ((bit_width(size) - 1) << 14); // Encode the size.
    switch (size) {
    case 2:
      out[1] = value.get();
      break;
    case 4:
      *reinterpret_cast<ulittle32_t *>(out + 1) = value.get();
      break;
    case 8:
      *reinterpret_cast<ulittle64_t *>(out + 1) = value.get();
      break;
    default:
      llvm_unreachable("invalid size");
    }
    break;
  case IMAGE_DVRT_ARM64X_FIXUP_TYPE_DELTA:
    int delta = value.get();
    // Negative offsets use a sign bit in the header.
    if (delta < 0) {
      *out |= 1 << 14;
      delta = -delta;
    }
    // Depending on the value, the delta is encoded with a shift of 2 or 3 bits.
    if (delta & 7) {
      assert(!(delta & 3));
      delta >>= 2;
    } else {
      *out |= (1 << 15);
      delta >>= 3;
    }
    out[1] = delta;
    assert(!(delta & ~0xffff));
    break;
  }
}

void DynamicRelocsChunk::finalize() {
  llvm::stable_sort(arm64xRelocs, [=](const Arm64XDynamicRelocEntry &a,
                                      const Arm64XDynamicRelocEntry &b) {
    return a.offset.get() < b.offset.get();
  });

  size = sizeof(coff_dynamic_reloc_table) + sizeof(coff_dynamic_relocation64);
  uint32_t prevPage = 0xfff;

  for (const Arm64XDynamicRelocEntry &entry : arm64xRelocs) {
    uint32_t page = entry.offset.get() & ~0xfff;
    if (page != prevPage) {
      size = alignTo(size, sizeof(uint32_t)) +
             sizeof(coff_base_reloc_block_header);
      prevPage = page;
    }
    size += entry.getSize();
  }

  size = alignTo(size, sizeof(uint32_t));
}

// Set the reloc value. The reloc entry must be allocated beforehand.
void DynamicRelocsChunk::set(Arm64XRelocVal offset, Arm64XRelocVal value) {
  uint32_t rva = offset.get();
  auto entry =
      llvm::find_if(arm64xRelocs, [rva](const Arm64XDynamicRelocEntry &e) {
        return e.offset.get() == rva;
      });
  assert(entry != arm64xRelocs.end());
  assert(!entry->value.get());
  entry->value = value;
}

void DynamicRelocsChunk::writeTo(uint8_t *buf) const {
  auto table = reinterpret_cast<coff_dynamic_reloc_table *>(buf);
  table->Version = 1;
  table->Size = sizeof(coff_dynamic_relocation64);
  buf += sizeof(*table);

  auto header = reinterpret_cast<coff_dynamic_relocation64 *>(buf);
  header->Symbol = IMAGE_DYNAMIC_RELOCATION_ARM64X;
  buf += sizeof(*header);

  coff_base_reloc_block_header *pageHeader = nullptr;
  size_t relocSize = 0;
  for (const Arm64XDynamicRelocEntry &entry : arm64xRelocs) {
    uint32_t page = entry.offset.get() & ~0xfff;
    if (!pageHeader || page != pageHeader->PageRVA) {
      relocSize = alignTo(relocSize, sizeof(uint32_t));
      if (pageHeader)
        pageHeader->BlockSize =
            buf + relocSize - reinterpret_cast<uint8_t *>(pageHeader);
      pageHeader =
          reinterpret_cast<coff_base_reloc_block_header *>(buf + relocSize);
      pageHeader->PageRVA = page;
      relocSize += sizeof(*pageHeader);
    }

    entry.writeTo(buf + relocSize);
    relocSize += entry.getSize();
  }
  relocSize = alignTo(relocSize, sizeof(uint32_t));
  pageHeader->BlockSize =
      buf + relocSize - reinterpret_cast<uint8_t *>(pageHeader);

  header->BaseRelocSize = relocSize;
  table->Size += relocSize;
  assert(size == sizeof(*table) + sizeof(*header) + relocSize);
}

} // namespace lld::coff
