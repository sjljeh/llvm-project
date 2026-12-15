//===- DLL.cpp ------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file defines various types of chunks for the DLL import or export
// descriptor tables. They are inherently Windows-specific.
// You need to read Microsoft PE/COFF spec to understand details
// about the data structures.
//
// If you are not particularly interested in linking against Windows
// DLL, you can skip this file, and you should still be able to
// understand the rest of the linker.
//
//===----------------------------------------------------------------------===//

#include "DLL.h"
#include "COFFLinkerContext.h"
#include "Chunks.h"
#include "SymbolTable.h"
#include "Target.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/DebugInfo/PDB/Native/RawTypes.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/NTRISCWinEH.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/RISCVWinEH.h"

using namespace llvm;
using namespace llvm::object;
using namespace llvm::support::endian;
using namespace llvm::COFF;

namespace lld::coff {
namespace {
void addTableRVAFixup(const COFFLinkerContext &ctx,
                      std::vector<pdb::FixupRecord> &out, uint32_t site,
                      uint32_t target, uint16_t flags = 0) {
  out.emplace_back(getAddr32NBRelocType(ctx.config.machine), flags, site,
                   target);
}

// Import table

// A chunk for the import descriptor table.
class HintNameChunk : public NonSectionChunk {
public:
  HintNameChunk(StringRef n, uint16_t h) : name(n), hint(h) {}

  size_t getSize() const override {
    // Starts with 2 byte Hint field, followed by a null-terminated string,
    // ends with 0 or 1 byte padding.
    return alignTo(name.size() + 3, 2);
  }

  void writeTo(uint8_t *buf) const override {
    memset(buf, 0, getSize());
    write16le(buf, hint);
    memcpy(buf + 2, name.data(), name.size());
  }

private:
  StringRef name;
  uint16_t hint;
};

// A chunk for the import descriptor table.
class LookupChunk : public NonSectionChunk {
public:
  explicit LookupChunk(COFFLinkerContext &ctx, Chunk *c)
      : hintName(c), ctx(ctx) {
    setAlignment(ctx.config.wordsize);
  }
  size_t getSize() const override { return ctx.config.wordsize; }

  void writeTo(uint8_t *buf) const override {
    if (ctx.config.is64())
      write64le(buf, hintName->getRVA());
    else
      write32le(buf, hintName->getRVA());
  }

  void getFixups(const COFFLinkerContext &linkerCtx,
                 std::vector<pdb::FixupRecord> &out) const override {
    // Named import slots contain a 32-bit RVA even in PE32+.
    addTableRVAFixup(linkerCtx, out, rva, hintName->getRVA());
  }

  Chunk *hintName;

private:
  COFFLinkerContext &ctx;
};

// A chunk for the import descriptor table.
// This chunk represent import-by-ordinal symbols.
// See Microsoft PE/COFF spec 7.1. Import Header for details.
class OrdinalOnlyChunk : public NonSectionChunk {
public:
  explicit OrdinalOnlyChunk(COFFLinkerContext &c, uint16_t v)
      : ordinal(v), ctx(c) {
    setAlignment(ctx.config.wordsize);
  }
  size_t getSize() const override { return ctx.config.wordsize; }

  void writeTo(uint8_t *buf) const override {
    // An import-by-ordinal slot has MSB 1 to indicate that
    // this is import-by-ordinal (and not import-by-name).
    if (ctx.config.is64()) {
      write64le(buf, (1ULL << 63) | ordinal);
    } else {
      write32le(buf, (1ULL << 31) | ordinal);
    }
  }

  uint16_t ordinal;

private:
  COFFLinkerContext &ctx;
};

// A chunk for the import descriptor table.
class ImportDirectoryChunk : public NonSectionChunk {
public:
  explicit ImportDirectoryChunk(Chunk *n) : dllName(n) { setAlignment(4); }
  size_t getSize() const override { return sizeof(ImportDirectoryTableEntry); }

  void writeTo(uint8_t *buf) const override {
    memset(buf, 0, getSize());

    auto *e = (coff_import_directory_table_entry *)(buf);
    e->ImportLookupTableRVA = lookupTab->getRVA();
    e->NameRVA = dllName->getRVA();
    e->ImportAddressTableRVA = addressTab->getRVA();
  }

  void getFixups(const COFFLinkerContext &ctx,
                 std::vector<pdb::FixupRecord> &out) const override {
    using Entry = coff_import_directory_table_entry;
    addTableRVAFixup(ctx, out, rva + offsetof(Entry, ImportLookupTableRVA),
                     lookupTab->getRVA());
    addTableRVAFixup(ctx, out, rva + offsetof(Entry, NameRVA),
                     dllName->getRVA());
    addTableRVAFixup(ctx, out, rva + offsetof(Entry, ImportAddressTableRVA),
                     addressTab->getRVA());
  }

  Chunk *dllName;
  Chunk *lookupTab;
  Chunk *addressTab;
};

// A chunk representing null terminator in the import table.
// Contents of this chunk is always null bytes.
class NullChunk : public NonSectionChunk {
public:
  explicit NullChunk(size_t n, uint32_t align) : size(n) {
    setAlignment(align);
  }
  explicit NullChunk(COFFLinkerContext &ctx)
      : NullChunk(ctx.config.wordsize, ctx.config.wordsize) {}
  explicit NullChunk(COFFLinkerContext &ctx, size_t n)
      : NullChunk(n, ctx.config.wordsize) {}
  size_t getSize() const override { return size; }

  void writeTo(uint8_t *buf) const override {
    memset(buf, 0, size);
  }

private:
  size_t size;
};

// A chunk for ARM64EC auxiliary IAT.
class AuxImportChunk : public NonSectionChunk {
public:
  explicit AuxImportChunk(ImportFile *file) : file(file) {
    setAlignment(sizeof(uint64_t));
  }
  size_t getSize() const override { return sizeof(uint64_t); }

  void writeTo(uint8_t *buf) const override {
    uint64_t impchkVA = 0;
    if (file->impchkThunk)
      impchkVA =
          file->impchkThunk->getRVA() + file->symtab.ctx.config.imageBase;
    write64le(buf, impchkVA);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    if (file->impchkThunk)
      res->emplace_back(rva, file->symtab.machine);
  }

  void getFixups(const COFFLinkerContext &,
                 std::vector<pdb::FixupRecord> &out) const override {
    if (file->impchkThunk)
      out.emplace_back(IMAGE_REL_ARM64_ADDR64, pdb::FixupRecord::Function, rva,
                       file->impchkThunk->getRVA());
  }

private:
  ImportFile *file;
};

static std::vector<std::vector<DefinedImportData *>>
binImports(COFFLinkerContext &ctx,
           const std::vector<DefinedImportData *> &imports) {
  // Group DLL-imported symbols by DLL name because that's how
  // symbols are laid out in the import descriptor table.
  auto less = [&ctx](const std::string &a, const std::string &b) {
    return ctx.config.dllOrder[a] < ctx.config.dllOrder[b];
  };
  std::map<std::string, std::vector<DefinedImportData *>, decltype(less)> m(
      less);
  for (DefinedImportData *sym : imports)
    m[sym->getDLLName().lower()].push_back(sym);

  std::vector<std::vector<DefinedImportData *>> v;
  for (auto &kv : m) {
    // Sort symbols by name for each group.
    std::vector<DefinedImportData *> &syms = kv.second;
    llvm::sort(syms, [](DefinedImportData *a, DefinedImportData *b) {
      auto getBaseName = [](DefinedImportData *sym) {
        StringRef name = sym->getName();
        name.consume_front("__imp_");
        // Skip aux_ part of ARM64EC function symbol name.
        if (sym->file->impchkThunk)
          name.consume_front("aux_");
        return name;
      };
      return getBaseName(a) < getBaseName(b);
    });
    v.push_back(std::move(syms));
  }
  return v;
}

// See Microsoft PE/COFF spec 4.3 for details.

// A chunk for the delay import descriptor table etnry.
class DelayDirectoryChunk : public NonSectionChunk {
public:
  explicit DelayDirectoryChunk(Chunk *n) : dllName(n) { setAlignment(4); }

  size_t getSize() const override {
    return sizeof(delay_import_directory_table_entry);
  }

  void writeTo(uint8_t *buf) const override {
    memset(buf, 0, getSize());

    auto *e = (delay_import_directory_table_entry *)(buf);
    e->Attributes = 1;
    e->Name = dllName->getRVA();
    e->ModuleHandle = moduleHandle->getRVA();
    e->DelayImportAddressTable = addressTab->getRVA();
    e->DelayImportNameTable = nameTab->getRVA();
    if (boundTab)
      e->BoundDelayImportTable = boundTab->getRVA();
    if (unloadTab)
      e->UnloadDelayImportTable = unloadTab->getRVA();
  }

  void getFixups(const COFFLinkerContext &ctx,
                 std::vector<pdb::FixupRecord> &out) const override {
    using Entry = delay_import_directory_table_entry;
    addTableRVAFixup(ctx, out, rva + offsetof(Entry, Name), dllName->getRVA());
    addTableRVAFixup(ctx, out, rva + offsetof(Entry, ModuleHandle),
                     moduleHandle->getRVA());
    addTableRVAFixup(ctx, out, rva + offsetof(Entry, DelayImportAddressTable),
                     addressTab->getRVA());
    addTableRVAFixup(ctx, out, rva + offsetof(Entry, DelayImportNameTable),
                     nameTab->getRVA());
    if (boundTab)
      addTableRVAFixup(ctx, out, rva + offsetof(Entry, BoundDelayImportTable),
                       boundTab->getRVA());
    if (unloadTab)
      addTableRVAFixup(ctx, out, rva + offsetof(Entry, UnloadDelayImportTable),
                       unloadTab->getRVA());
  }

  Chunk *dllName;
  Chunk *moduleHandle;
  Chunk *addressTab;
  Chunk *nameTab;
  Chunk *boundTab = nullptr;
  Chunk *unloadTab = nullptr;
};

// Initial contents for delay-loaded functions.
// This code calls __delayLoadHelper2 function to resolve a symbol
// which then overwrites its jump table slot with the result
// for subsequent function calls.
static const uint8_t thunkX64[] = {
    0x48, 0x8D, 0x05, 0, 0, 0, 0,       // lea     rax, [__imp_<FUNCNAME>]
    0xE9, 0, 0, 0, 0,                   // jmp     __tailMerge_<lib>
};

static const uint8_t tailMergeX64[] = {
    0x48, 0x89, 0x4C, 0x24, 0x08,          // mov    qword ptr [rsp+8], rcx
    0x48, 0x89, 0x54, 0x24, 0x10,          // mov    qword ptr [rsp+10h], rdx
    0x4C, 0x89, 0x44, 0x24, 0x18,          // mov    qword ptr [rsp+18h], r8
    0x4C, 0x89, 0x4C, 0x24, 0x20,          // mov    qword ptr [rsp+20h], r9
    0x48, 0x83, 0xEC, 0x68,                // sub    rsp, 68h
    0x66, 0x0F, 0x7F, 0x44, 0x24, 0x20,    // movdqa xmmword ptr [rsp+20h], xmm0
    0x66, 0x0F, 0x7F, 0x4C, 0x24, 0x30,    // movdqa xmmword ptr [rsp+30h], xmm1
    0x66, 0x0F, 0x7F, 0x54, 0x24, 0x40,    // movdqa xmmword ptr [rsp+40h], xmm2
    0x66, 0x0F, 0x7F, 0x5C, 0x24, 0x50,    // movdqa xmmword ptr [rsp+50h], xmm3
    0x48, 0x8B, 0xD0,                      // mov    rdx, rax
    0x48, 0x8D, 0x0D, 0, 0, 0, 0,          // lea    rcx, [___DELAY_IMPORT_...]
    0xE8, 0, 0, 0, 0,                      // call   __delayLoadHelper2
    0x66, 0x0F, 0x6F, 0x44, 0x24, 0x20,    // movdqa xmm0, xmmword ptr [rsp+20h]
    0x66, 0x0F, 0x6F, 0x4C, 0x24, 0x30,    // movdqa xmm1, xmmword ptr [rsp+30h]
    0x66, 0x0F, 0x6F, 0x54, 0x24, 0x40,    // movdqa xmm2, xmmword ptr [rsp+40h]
    0x66, 0x0F, 0x6F, 0x5C, 0x24, 0x50,    // movdqa xmm3, xmmword ptr [rsp+50h]
    0x48, 0x8B, 0x4C, 0x24, 0x70,          // mov    rcx, qword ptr [rsp+70h]
    0x48, 0x8B, 0x54, 0x24, 0x78,          // mov    rdx, qword ptr [rsp+78h]
    0x4C, 0x8B, 0x84, 0x24, 0x80, 0, 0, 0, // mov    r8, qword ptr [rsp+80h]
    0x4C, 0x8B, 0x8C, 0x24, 0x88, 0, 0, 0, // mov    r9, qword ptr [rsp+88h]
    0x48, 0x83, 0xC4, 0x68,                // add    rsp, 68h
    0xFF, 0xE0,                            // jmp    rax
};

static const uint8_t tailMergeUnwindInfoX64[] = {
    0x01,       // Version=1, Flags=UNW_FLAG_NHANDLER
    0x18,       // Size of prolog
    0x01,       // Count of unwind codes
    0x00,       // No frame register
    0x18, 0xC2, // Offset 0x18: UWOP_ALLOC_SMALL(0x68)
    0x00, 0x00  // Padding to align on 32-bits
};

static const uint8_t thunkX86[] = {
    0xB8, 0, 0, 0, 0,  // mov   eax, offset ___imp__<FUNCNAME>
    0xE9, 0, 0, 0, 0,  // jmp   __tailMerge_<lib>
};

static const uint8_t tailMergeX86[] = {
    0x51,              // push  ecx
    0x52,              // push  edx
    0x50,              // push  eax
    0x68, 0, 0, 0, 0,  // push  offset ___DELAY_IMPORT_DESCRIPTOR_<DLLNAME>_dll
    0xE8, 0, 0, 0, 0,  // call  ___delayLoadHelper2@8
    0x5A,              // pop   edx
    0x59,              // pop   ecx
    0xFF, 0xE0,        // jmp   eax
};

// As link.exe does, jump to the tail merge through a literal, which needs a
// word-aligned thunk and a base relocation.
static const uint8_t thunkARM[] = {
    0x40, 0xf2, 0x00, 0x0c, // mov.w   ip, #0 __imp_<FUNCNAME>
    0xc0, 0xf2, 0x00, 0x0c, // mov.t   ip, #0 __imp_<FUNCNAME>
    0xdf, 0xf8, 0x00, 0xf0, // ldr.w   pc, [pc, #0]
    0x00, 0x00, 0x00, 0x00, // .word   __tailMerge_<lib> + 1
};

static const uint8_t tailMergeARM[] = {
    0x2d, 0xe9, 0x0f, 0x48, // push.w  {r0, r1, r2, r3, r11, lr}
    0x0d, 0xf2, 0x10, 0x0b, // addw    r11, sp, #16
    0x2d, 0xed, 0x10, 0x0b, // vpush   {d0, d1, d2, d3, d4, d5, d6, d7}
    0x61, 0x46,             // mov     r1, ip
    0x40, 0xf2, 0x00, 0x00, // mov.w   r0, #0 DELAY_IMPORT_DESCRIPTOR
    0xc0, 0xf2, 0x00, 0x00, // mov.t   r0, #0 DELAY_IMPORT_DESCRIPTOR
    0x40, 0xf2, 0x00, 0x02, // mov.w   r2, #0 __delayLoadHelper2
    0xc0, 0xf2, 0x00, 0x02, // mov.t   r2, #0 __delayLoadHelper2
    0x90, 0x47,             // blx     r2
    0x84, 0x46,             // mov     ip, r0
    0xbd, 0xec, 0x10, 0x0b, // vpop    {d0, d1, d2, d3, d4, d5, d6, d7}
    0xbd, 0xe8, 0x0f, 0x48, // pop.w   {r0, r1, r2, r3, r11, lr}
    0x60, 0x47,             // bx      ip
};

static const uint8_t thunkARM64[] = {
    0x11, 0x00, 0x00, 0x90, // adrp    x17, #0      __imp_<FUNCNAME>
    0x31, 0x02, 0x00, 0x91, // add     x17, x17, #0 :lo12:__imp_<FUNCNAME>
    0x00, 0x00, 0x00, 0x14, // b       __tailMerge_<lib>
};

static const uint8_t thunkRISCV64[] = {
    0x97, 0x02, 0x00, 0x00, // auipc t0, 0     __imp_<FUNCNAME>
    0x93, 0x82, 0x02, 0x00, // addi  t0, t0, 0
    0x17, 0x03, 0x00, 0x00, // auipc t1, 0     __tailMerge_<lib>
    0x67, 0x00, 0x03, 0x00, // jr    t1
};

// Preserve all integer and floating-point argument registers and the caller's
// return address. The default RISC-V Windows profile uses the lp64d ABI, so a
// delayed function can receive arguments in either a0-a7 or fa0-fa7.
static const uint8_t tailMergeRISCV64[] = {
    0x13, 0x01, 0x01, 0xf7, // addi sp, sp, -144
    0x23, 0x30, 0x11, 0x04, // sd   ra, 64(sp)
    0x23, 0x30, 0xa1, 0x00, // sd   a0, 0(sp)
    0x23, 0x34, 0xb1, 0x00, // sd   a1, 8(sp)
    0x23, 0x38, 0xc1, 0x00, // sd   a2, 16(sp)
    0x23, 0x3c, 0xd1, 0x00, // sd   a3, 24(sp)
    0x23, 0x30, 0xe1, 0x02, // sd   a4, 32(sp)
    0x23, 0x34, 0xf1, 0x02, // sd   a5, 40(sp)
    0x23, 0x38, 0x01, 0x03, // sd   a6, 48(sp)
    0x23, 0x3c, 0x11, 0x03, // sd   a7, 56(sp)
    0x27, 0x34, 0xa1, 0x04, // fsd  fa0, 72(sp)
    0x27, 0x38, 0xb1, 0x04, // fsd  fa1, 80(sp)
    0x27, 0x3c, 0xc1, 0x04, // fsd  fa2, 88(sp)
    0x27, 0x30, 0xd1, 0x06, // fsd  fa3, 96(sp)
    0x27, 0x34, 0xe1, 0x06, // fsd  fa4, 104(sp)
    0x27, 0x38, 0xf1, 0x06, // fsd  fa5, 112(sp)
    0x27, 0x3c, 0x01, 0x07, // fsd  fa6, 120(sp)
    0x27, 0x30, 0x11, 0x09, // fsd  fa7, 128(sp)
    0x93, 0x85, 0x02, 0x00, // mv   a1, t0
    0x17, 0x05, 0x00, 0x00, // auipc a0, 0    DELAY_IMPORT_DESCRIPTOR
    0x13, 0x05, 0x05, 0x00, // addi a0, a0, 0
    0x97, 0x00, 0x00, 0x00, // auipc ra, 0    __delayLoadHelper2
    0xe7, 0x80, 0x00, 0x00, // jalr ra
    0x13, 0x03, 0x05, 0x00, // mv   t1, a0
    0x03, 0x35, 0x01, 0x00, // ld   a0, 0(sp)
    0x83, 0x35, 0x81, 0x00, // ld   a1, 8(sp)
    0x03, 0x36, 0x01, 0x01, // ld   a2, 16(sp)
    0x83, 0x36, 0x81, 0x01, // ld   a3, 24(sp)
    0x03, 0x37, 0x01, 0x02, // ld   a4, 32(sp)
    0x83, 0x37, 0x81, 0x02, // ld   a5, 40(sp)
    0x03, 0x38, 0x01, 0x03, // ld   a6, 48(sp)
    0x83, 0x38, 0x81, 0x03, // ld   a7, 56(sp)
    0x07, 0x35, 0x81, 0x04, // fld  fa0, 72(sp)
    0x87, 0x35, 0x01, 0x05, // fld  fa1, 80(sp)
    0x07, 0x36, 0x81, 0x05, // fld  fa2, 88(sp)
    0x87, 0x36, 0x01, 0x06, // fld  fa3, 96(sp)
    0x07, 0x37, 0x81, 0x06, // fld  fa4, 104(sp)
    0x87, 0x37, 0x01, 0x07, // fld  fa5, 112(sp)
    0x07, 0x38, 0x81, 0x07, // fld  fa6, 120(sp)
    0x87, 0x38, 0x01, 0x08, // fld  fa7, 128(sp)
    0x83, 0x30, 0x01, 0x04, // ld   ra, 64(sp)
    0x13, 0x01, 0x01, 0x09, // addi sp, sp, 144
    0x67, 0x00, 0x03, 0x00, // jr   t1
};

static const uint8_t tailMergeARM64[] = {
    0xfd, 0x7b, 0xb2, 0xa9, // stp     x29, x30, [sp, #-224]!
    0xfd, 0x03, 0x00, 0x91, // mov     x29, sp
    0xe0, 0x07, 0x01, 0xa9, // stp     x0, x1, [sp, #16]
    0xe2, 0x0f, 0x02, 0xa9, // stp     x2, x3, [sp, #32]
    0xe4, 0x17, 0x03, 0xa9, // stp     x4, x5, [sp, #48]
    0xe6, 0x1f, 0x04, 0xa9, // stp     x6, x7, [sp, #64]
    0xe8, 0x2b, 0x00, 0xf9, // str     x8,     [sp, #80]
    0xe0, 0x07, 0x03, 0xad, // stp     q0, q1, [sp, #96]
    0xe2, 0x0f, 0x04, 0xad, // stp     q2, q3, [sp, #128]
    0xe4, 0x17, 0x05, 0xad, // stp     q4, q5, [sp, #160]
    0xe6, 0x1f, 0x06, 0xad, // stp     q6, q7, [sp, #192]
    0xe1, 0x03, 0x11, 0xaa, // mov     x1, x17
    0x00, 0x00, 0x00, 0x90, // adrp    x0, #0     DELAY_IMPORT_DESCRIPTOR
    0x00, 0x00, 0x00, 0x91, // add     x0, x0, #0 :lo12:DELAY_IMPORT_DESCRIPTOR
    0x02, 0x00, 0x00, 0x90, // adrp    x2, #0     __delayLoadHelper2
    0x42, 0x00, 0x00, 0x91, // add     x2, x2, #0 :lo12:__delayLoadHelper2
    0x40, 0x00, 0x3f, 0xd6, // blr     x2
    0xf0, 0x03, 0x00, 0xaa, // mov     x16, x0
    0xe6, 0x1f, 0x46, 0xad, // ldp     q6, q7, [sp, #192]
    0xe4, 0x17, 0x45, 0xad, // ldp     q4, q5, [sp, #160]
    0xe2, 0x0f, 0x44, 0xad, // ldp     q2, q3, [sp, #128]
    0xe0, 0x07, 0x43, 0xad, // ldp     q0, q1, [sp, #96]
    0xe8, 0x2b, 0x40, 0xf9, // ldr     x8,     [sp, #80]
    0xe6, 0x1f, 0x44, 0xa9, // ldp     x6, x7, [sp, #64]
    0xe4, 0x17, 0x43, 0xa9, // ldp     x4, x5, [sp, #48]
    0xe2, 0x0f, 0x42, 0xa9, // ldp     x2, x3, [sp, #32]
    0xe0, 0x07, 0x41, 0xa9, // ldp     x0, x1, [sp, #16]
    0xfd, 0x7b, 0xce, 0xa8, // ldp     x29, x30, [sp], #224
    0x00, 0x02, 0x1f, 0xd6, // br      x16
};

// See
// https://learn.microsoft.com/en-us/cpp/build/arm64-exception-handling#xdata-records
static const uint8_t tailMergeUnwindInfoARM64[] = {
    0x1d, 0x00, 0x40, 0x30, // FunctionLength=29, EpilogCount=1, CodeWords=6
    0x12, 0x00, 0x00, 0x03, // Epilog at instruction 18, codes at index 12
    0xe3, 0xe3, 0xe3, 0xe3, // nop x4 (stp q6..q0)
    0xe3, 0xe3, 0xe3, 0xe3, // nop x4 (str x8, stp x6..x2)
    0xe3, 0xe1, 0x9b, 0xe4, // nop (stp x0, x1), set_fp, save_fplr_x #224, end
    0xe3, 0xe3, 0xe3, 0xe3, // nop x4 (ldp q6..q0)
    0xe3, 0xe3, 0xe3, 0xe3, // nop x4 (ldr x8, ldp x6..x2)
    0xe3, 0x9b, 0xe4, 0xe3, // nop (ldp x0, x1), save_fplr_x #224, end, padding
};
static_assert(sizeof(tailMergeARM64) == 29 * 4,
              "tailMergeUnwindInfoARM64 describes 29 instructions");

// A chunk for the delay import thunk.
class ThunkChunkX64 : public NonSectionCodeChunk {
public:
  ThunkChunkX64(Defined *i, Chunk *tm) : imp(i), tailMerge(tm) {}

  size_t getSize() const override { return sizeof(thunkX64); }
  MachineTypes getMachine() const override { return AMD64; }

  void writeTo(uint8_t *buf) const override {
    memcpy(buf, thunkX64, sizeof(thunkX64));
    write32le(buf + iatOffset,
              imp->getRVA() - rva - iatOffset - sizeof(uint32_t));
    write32le(buf + jumpOffset,
              tailMerge->getRVA() - rva - jumpOffset - sizeof(uint32_t));
  }

  void getFixups(const COFFLinkerContext &ctx,
                 std::vector<pdb::FixupRecord> &out) const override {
    uint16_t flags =
        isArm64EC(ctx.config.machine) ? pdb::FixupRecord::Guest : 0;
    out.emplace_back(IMAGE_REL_AMD64_REL32, flags, rva + iatOffset,
                     imp->getRVA());
    out.emplace_back(IMAGE_REL_AMD64_REL32, flags, rva + jumpOffset,
                     tailMerge->getRVA());
  }

  Defined *imp = nullptr;
  Chunk *tailMerge = nullptr;

private:
  static constexpr uint32_t iatOffset = 3;
  static constexpr uint32_t jumpOffset = 8;
};

class TailMergeChunkX64 : public NonSectionCodeChunk {
public:
  TailMergeChunkX64(Chunk *d, Defined *h) : desc(d), helper(h) {}

  size_t getSize() const override { return sizeof(tailMergeX64); }
  MachineTypes getMachine() const override { return AMD64; }

  void writeTo(uint8_t *buf) const override {
    memcpy(buf, tailMergeX64, sizeof(tailMergeX64));
    write32le(buf + descOffset,
              desc->getRVA() - rva - descOffset - sizeof(uint32_t));
    write32le(buf + helperOffset,
              helper->getRVA() - rva - helperOffset - sizeof(uint32_t));
  }

  void getFixups(const COFFLinkerContext &ctx,
                 std::vector<pdb::FixupRecord> &out) const override {
    uint16_t flags =
        isArm64EC(ctx.config.machine) ? pdb::FixupRecord::Guest : 0;
    out.emplace_back(IMAGE_REL_AMD64_REL32, flags, rva + descOffset,
                     desc->getRVA());
    out.emplace_back(IMAGE_REL_AMD64_REL32, flags | pdb::FixupRecord::Function,
                     rva + helperOffset, helper->getRVA());
  }

  Chunk *desc = nullptr;
  Defined *helper = nullptr;

private:
  static constexpr uint32_t descOffset = 54;
  static constexpr uint32_t helperOffset = 59;
};

class TailMergePDataChunkX64 : public NonSectionChunk {
public:
  TailMergePDataChunkX64(Chunk *tm, Chunk *unwind) : tm(tm), unwind(unwind) {
    // See
    // https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64#struct-runtime_function
    setAlignment(4);
  }

  size_t getSize() const override { return 3 * sizeof(uint32_t); }
  MachineTypes getMachine() const override { return AMD64; }

  void writeTo(uint8_t *buf) const override {
    write32le(buf + 0, tm->getRVA()); // TailMergeChunk start RVA
    write32le(buf + 4, tm->getRVA() + tm->getSize()); // TailMergeChunk stop RVA
    write32le(buf + 8, unwind->getRVA());             // UnwindInfo RVA
  }

  void getFixups(const COFFLinkerContext &ctx,
                 std::vector<pdb::FixupRecord> &out) const override {
    uint16_t flags =
        isArm64EC(ctx.config.machine) ? pdb::FixupRecord::Guest : 0;
    // The end field encodes the function size as an addend to its start.
    out.emplace_back(IMAGE_REL_AMD64_ADDR32NB, flags, rva, tm->getRVA());
    out.emplace_back(IMAGE_REL_AMD64_ADDR32NB, flags, rva + 4, tm->getRVA());
    out.emplace_back(IMAGE_REL_AMD64_ADDR32NB, flags, rva + 8,
                     unwind->getRVA());
  }

  Chunk *tm = nullptr;
  Chunk *unwind = nullptr;
};

class TailMergeUnwindInfoX64 : public NonSectionChunk {
public:
  TailMergeUnwindInfoX64() {
    // See
    // https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64#struct-unwind_info
    setAlignment(4);
  }

  size_t getSize() const override { return sizeof(tailMergeUnwindInfoX64); }
  MachineTypes getMachine() const override { return AMD64; }

  void writeTo(uint8_t *buf) const override {
    memcpy(buf, tailMergeUnwindInfoX64, sizeof(tailMergeUnwindInfoX64));
  }
};

// Unwind data for TailMergeChunkARM, as written by link.exe: a function that
// pushes {r0-r3, r11, lr} and {d0-d7}, and ends in "bx r12". FunctionLength is
// written from the chunk's final size (38 bytes for short BL, 44 for MOVW/MOVT).
static const uint8_t tailMergeUnwindInfoARM[] = {
    0x13, 0x00, 0x20, 0x33, // FunctionLength=19, E=1, EpilogueStart=6,
                            // CodeWords=3
    0xf5, 0x07,             // vpush {d0-d7}
    0xfc,                   // nop.w
    0xa8, 0x0f,             // push.w {r0-r3, r11, lr}
    0xff,                   // end
    0xf5, 0x07,             // vpop {d0-d7}
    0xa8, 0x0f,             // pop.w {r0-r3, r11, lr}
    0xfd,                   // bx <reg>
    0x00,
};

class TailMergeUnwindInfoARM : public NonSectionChunk {
public:
  explicit TailMergeUnwindInfoARM(Chunk *tm) : tm(tm) { setAlignment(4); }
  size_t getSize() const override { return sizeof(tailMergeUnwindInfoARM); }
  MachineTypes getMachine() const override { return ARMNT; }
  void writeTo(uint8_t *buf) const override {
    memcpy(buf, tailMergeUnwindInfoARM, sizeof(tailMergeUnwindInfoARM));
    uint32_t len = tm->getSize() / 2;
    write32le(buf, (read32le(buf) & ~0x3ffffu) | (len & 0x3ffffu));
  }

  Chunk *tm;
};

class TailMergePDataChunkARM : public NonSectionChunk {
public:
  TailMergePDataChunkARM(Chunk *tm, Chunk *unwind) : tm(tm), unwind(unwind) {
    setAlignment(4);
  }
  size_t getSize() const override { return 2 * sizeof(uint32_t); }
  MachineTypes getMachine() const override { return ARMNT; }
  void writeTo(uint8_t *buf) const override {
    write32le(buf + 0, tm->getRVA() | 1); // Thumb code
    write32le(buf + 4, unwind->getRVA());
  }

  Chunk *tm;
  Chunk *unwind;
};

class ThunkChunkX86 : public NonSectionCodeChunk {
public:
  ThunkChunkX86(COFFLinkerContext &ctx, Defined *i, Chunk *tm)
      : imp(i), tailMerge(tm), ctx(ctx) {}

  size_t getSize() const override { return sizeof(thunkX86); }
  MachineTypes getMachine() const override { return I386; }

  void writeTo(uint8_t *buf) const override {
    memcpy(buf, thunkX86, sizeof(thunkX86));
    write32le(buf + 1, imp->getRVA() + ctx.config.imageBase);
    write32le(buf + 6, tailMerge->getRVA() - rva - 10);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    res->emplace_back(rva + 1, ctx.config.machine);
  }

  void getFixups(const COFFLinkerContext &ctx,
                 std::vector<pdb::FixupRecord> &out) const override {
    out.emplace_back(IMAGE_REL_I386_DIR32, 0, rva + 1, imp->getRVA());
    out.emplace_back(IMAGE_REL_I386_REL32, 0, rva + 6, tailMerge->getRVA());
  }

  Defined *imp = nullptr;
  Chunk *tailMerge = nullptr;

private:
  const COFFLinkerContext &ctx;
};

class TailMergeChunkX86 : public NonSectionCodeChunk {
public:
  TailMergeChunkX86(COFFLinkerContext &ctx, Chunk *d, Defined *h)
      : desc(d), helper(h), ctx(ctx) {}

  size_t getSize() const override { return sizeof(tailMergeX86); }
  MachineTypes getMachine() const override { return I386; }

  void writeTo(uint8_t *buf) const override {
    memcpy(buf, tailMergeX86, sizeof(tailMergeX86));
    write32le(buf + 4, desc->getRVA() + ctx.config.imageBase);
    write32le(buf + 9, helper->getRVA() - rva - 13);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    res->emplace_back(rva + 4, ctx.config.machine);
  }

  void getFixups(const COFFLinkerContext &ctx,
                 std::vector<pdb::FixupRecord> &out) const override {
    out.emplace_back(IMAGE_REL_I386_DIR32, 0, rva + 4, desc->getRVA());
    out.emplace_back(IMAGE_REL_I386_REL32, pdb::FixupRecord::Function, rva + 9,
                     helper->getRVA());
  }

  Chunk *desc = nullptr;
  Defined *helper = nullptr;

private:
  const COFFLinkerContext &ctx;
};

class ThunkChunkARM : public NonSectionCodeChunk {
public:
  ThunkChunkARM(COFFLinkerContext &ctx, Defined *i, Chunk *tm)
      : imp(i), tailMerge(tm), ctx(ctx) {
    setAlignment(4);
  }

  size_t getSize() const override { return sizeof(thunkARM); }
  MachineTypes getMachine() const override { return ARMNT; }

  void writeTo(uint8_t *buf) const override {
    memcpy(buf, thunkARM, sizeof(thunkARM));
    applyMOV32T(buf + 0, imp->getRVA() + ctx.config.imageBase);
    write32le(buf + 12, tailMerge->getRVA() + ctx.config.imageBase + 1);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    res->emplace_back(rva + 0, IMAGE_REL_BASED_ARM_MOV32T);
    res->emplace_back(rva + 12, IMAGE_REL_BASED_HIGHLOW);
  }

  Defined *imp = nullptr;
  Chunk *tailMerge = nullptr;

private:
  const COFFLinkerContext &ctx;
};

class TailMergeChunkARM : public NonSectionCodeChunk {
public:
  // link.exe calls __delayLoadHelper2 with a BL (shortCall), which makes the
  // function 6 bytes shorter but reaches only 16 MiB. Otherwise the helper's
  // address is loaded with MOVW/MOVT and called with BLX, since it can be
  // further away.
  TailMergeChunkARM(COFFLinkerContext &ctx, Chunk *d, Defined *h,
                    bool shortCall)
      : desc(d), helper(h), shortCall(shortCall), ctx(ctx) {
    setAlignment(2);
  }

  size_t getSize() const override {
    return sizeof(tailMergeARM) - (shortCall ? 6 : 0);
  }
  MachineTypes getMachine() const override { return ARMNT; }

  bool needsLongCall() const {
    if (!helper)
      return false;
    if (!isARMThumbTarget(helper))
      return true;
    int64_t diff = int64_t(helper->getRVA()) - int64_t(rva) - 26;
    return !isInt<25>(diff);
  }

  bool verifyRanges() override { return !shortCall || !needsLongCall(); }

  uint32_t extendRanges() override {
    if (shortCall && needsLongCall()) {
      shortCall = false;
      return 6;
    }
    return 0;
  }

  void writeTo(uint8_t *buf) const override {
    if (shortCall) {
      memcpy(buf, tailMergeARM, 22);
      write32le(buf + 22, 0xd000f000); // bl __delayLoadHelper2
      memcpy(buf + 26, tailMergeARM + 32, sizeof(tailMergeARM) - 32);
    } else {
      memcpy(buf, tailMergeARM, sizeof(tailMergeARM));
    }
    applyMOV32T(buf + 14, desc->getRVA() + ctx.config.imageBase);
    if (!helper)
      return;
    if (shortCall)
      applyBranch24T(buf + 22, int64_t(helper->getRVA()) - int64_t(rva) - 26);
    else
      applyMOV32T(buf + 22, getARMTargetRVA(helper) + ctx.config.imageBase);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    res->emplace_back(rva + 14, IMAGE_REL_BASED_ARM_MOV32T);
    if (!shortCall)
      res->emplace_back(rva + 22, IMAGE_REL_BASED_ARM_MOV32T);
  }

  Chunk *desc = nullptr;
  Defined *helper = nullptr;
  bool shortCall;

private:
  const COFFLinkerContext &ctx;
};

class ThunkChunkARM64 : public NonSectionCodeChunk {
public:
  ThunkChunkARM64(Defined *i, Chunk *tm) : imp(i), tailMerge(tm) {
    setAlignment(4);
  }

  size_t getSize() const override { return sizeof(thunkARM64); }
  MachineTypes getMachine() const override { return ARM64; }

  void writeTo(uint8_t *buf) const override {
    memcpy(buf, thunkARM64, sizeof(thunkARM64));
    applyArm64Addr(buf + 0, imp->getRVA(), rva + 0, 12);
    applyArm64Imm(buf + 4, imp->getRVA() & 0xfff, 0);
    applyArm64Branch26(buf + 8, int64_t(tailMerge->getRVA()) - rva - 8);
  }

  void getFixups(const COFFLinkerContext &,
                 std::vector<pdb::FixupRecord> &out) const override {
    out.emplace_back(IMAGE_REL_ARM64_PAGEBASE_REL21, 0, rva, imp->getRVA());
    out.emplace_back(IMAGE_REL_ARM64_PAGEOFFSET_12A, 0, rva + 4, imp->getRVA());
    out.emplace_back(IMAGE_REL_ARM64_BRANCH26, 0, rva + 8, tailMerge->getRVA());
  }

  Defined *imp = nullptr;
  Chunk *tailMerge = nullptr;
};

class TailMergeChunkARM64 : public NonSectionCodeChunk {
public:
  // link.exe calls __delayLoadHelper2 with a BL instead of ADRP/ADD/BLR
  // (shortCall), which makes the function 8 bytes shorter.
  TailMergeChunkARM64(Chunk *d, Defined *h, bool shortCall)
      : desc(d), helper(h), shortCall(shortCall) {
    setAlignment(4);
  }

  size_t getSize() const override {
    return sizeof(tailMergeARM64) - (shortCall ? 8 : 0);
  }
  MachineTypes getMachine() const override { return ARM64; }

  bool needsLongCall() const {
    if (!helper)
      return false;
    int64_t diff = int64_t(helper->getRVA()) - int64_t(rva + 56);
    return !isInt<28>(diff);
  }

  bool verifyRanges() override { return !shortCall || !needsLongCall(); }

  uint32_t extendRanges() override {
    if (shortCall && needsLongCall()) {
      shortCall = false;
      return 8;
    }
    return 0;
  }

  void writeTo(uint8_t *buf) const override {
    if (shortCall) {
      memcpy(buf, tailMergeARM64, 56);
      write32le(buf + 56, 0x94000000); // bl __delayLoadHelper2
      memcpy(buf + 60, tailMergeARM64 + 68, sizeof(tailMergeARM64) - 68);
    } else {
      memcpy(buf, tailMergeARM64, sizeof(tailMergeARM64));
    }
    applyArm64Addr(buf + descOffset, desc->getRVA(), rva + descOffset, 12);
    applyArm64Imm(buf + descOffset + 4, desc->getRVA() & 0xfff, 0);
    if (!helper)
      return;
    if (shortCall) {
      applyArm64Branch26(buf + helperOffset,
                         int64_t(helper->getRVA()) - (rva + helperOffset));
    } else {
      applyArm64Addr(buf + helperOffset, helper->getRVA(), rva + helperOffset,
                     12);
      applyArm64Imm(buf + helperOffset + 4, helper->getRVA() & 0xfff, 0);
    }
  }

  void getFixups(const COFFLinkerContext &,
                 std::vector<pdb::FixupRecord> &out) const override {
    auto addPair = [&](uint32_t offset, uint32_t target, uint16_t flags) {
      out.emplace_back(IMAGE_REL_ARM64_PAGEBASE_REL21, flags, rva + offset,
                       target);
      out.emplace_back(IMAGE_REL_ARM64_PAGEOFFSET_12A, flags, rva + offset + 4,
                       target);
    };
    addPair(descOffset, desc->getRVA(), 0);
    if (helper) {
      if (shortCall)
        out.emplace_back(IMAGE_REL_ARM64_BRANCH26, pdb::FixupRecord::Function,
                         rva + helperOffset, helper->getRVA());
      else
        addPair(helperOffset, helper->getRVA(), pdb::FixupRecord::Function);
    }
  }

  Chunk *desc = nullptr;
  Defined *helper = nullptr;
  bool shortCall;

private:
  static constexpr uint32_t descOffset = 48;
  static constexpr uint32_t helperOffset = 56;
};

// Packed unwind data for the short form of TailMergeChunkARM64, as written
// by link.exe: a 108-byte function with a 224-byte frame record (CR=3).
class TailMergePackedPDataChunkARM64 : public NonSectionChunk {
public:
  TailMergePackedPDataChunkARM64(Chunk *tm) : tm(tm) { setAlignment(4); }
  size_t getSize() const override { return 2 * sizeof(uint32_t); }
  MachineTypes getMachine() const override { return ARM64; }

  void writeTo(uint8_t *buf) const override {
    write32le(buf, tm->getRVA());
    uint32_t len = tm->getSize() / 4;
    write32le(buf + 4, 1 | (len << 2) | (3 << 21) | ((224 / 16) << 23));
  }

  Chunk *tm;
};

class TailMergePDataChunkARM64 : public NonSectionChunk {
public:
  TailMergePDataChunkARM64(Chunk *tm, Chunk *unwind) : tm(tm), unwind(unwind) {
    // See
    // https://learn.microsoft.com/en-us/cpp/build/arm64-exception-handling#pdata-records
    setAlignment(4);
  }

  size_t getSize() const override { return 2 * sizeof(uint32_t); }
  MachineTypes getMachine() const override { return ARM64; }

  void writeTo(uint8_t *buf) const override {
    write32le(buf + 0, tm->getRVA());     // TailMergeChunk start RVA
    write32le(buf + 4, unwind->getRVA()); // UnwindInfo RVA
  }

  Chunk *tm = nullptr;
  Chunk *unwind = nullptr;
};

class TailMergeUnwindInfoARM64 : public NonSectionChunk {
public:
  TailMergeUnwindInfoARM64() { setAlignment(4); }

  size_t getSize() const override { return sizeof(tailMergeUnwindInfoARM64); }
  MachineTypes getMachine() const override { return ARM64; }

  void writeTo(uint8_t *buf) const override {
    memcpy(buf, tailMergeUnwindInfoARM64, sizeof(tailMergeUnwindInfoARM64));
  }
};

class ThunkChunkRISCV64 : public NonSectionCodeChunk {
public:
  ThunkChunkRISCV64(Defined *i, Chunk *tm) : imp(i), tailMerge(tm) {
    setAlignment(4);
  }
  size_t getSize() const override { return sizeof(thunkRISCV64); }
  MachineTypes getMachine() const override { return RISCV64; }

  void writeTo(uint8_t *buf) const override {
    memcpy(buf, thunkRISCV64, sizeof(thunkRISCV64));
    applyRISCVPCRelPair(buf, int64_t(imp->getRVA()) - rva, "delay import thunk");
    applyRISCVPCRelPair(buf + 8, int64_t(tailMerge->getRVA()) - rva - 8, "delay import tail branch");
  }

  Defined *imp = nullptr;
  Chunk *tailMerge = nullptr;
};

// Windows NT PowerPC IAT slots hold function descriptors, so each delay-load
// thunk starts with its own {code, TOC} descriptor. The code loads the IAT
// slot address into r12 and branches to the shared tail merge.
static void writePPCHaLo(uint8_t *buf, uint32_t va) {
  write16le(buf, (va + 0x8000) >> 16);
  write16le(buf + 4, va & 0xffff);
}

static void addPPCHaLoBaserels(std::vector<Baserel> *res, uint32_t rva, uint32_t va) {
  res->emplace_back(rva, IMAGE_REL_BASED_HIGHADJ, va & 0xffff);
  res->emplace_back(rva + 4, IMAGE_REL_BASED_LOW);
}

static uint32_t getPPCTocVA(COFFLinkerContext &ctx) {
  if (auto *d = dyn_cast_or_null<Defined>(ctx.symtab.find(".toc")))
    return d->getRVA() + ctx.config.imageBase;
  return 0;
}

class ThunkChunkPPC : public NonSectionCodeChunk {
public:
  ThunkChunkPPC(COFFLinkerContext &ctx, Defined *i, Chunk *tm) : imp(i), tailMerge(tm), ctx(ctx) {
    setAlignment(4);
  }
  size_t getSize() const override { return 20; }
  MachineTypes getMachine() const override { return IMAGE_FILE_MACHINE_POWERPC; }

  void writeTo(uint8_t *buf) const override {
    uint32_t base = ctx.config.imageBase;
    write32le(buf, rva + 8 + base);
    write32le(buf + 4, getPPCTocVA(ctx));
    write32le(buf + 8, 0x3d800000);  // lis   r12, __imp_x@ha
    write32le(buf + 12, 0x398c0000); // addi  r12, r12, __imp_x@l
    writePPCHaLo(buf + 8, imp->getRVA() + base);
    int32_t disp = int32_t(tailMerge->getRVA()) - int32_t(rva + 16);
    if (!isInt<26>(disp))
      error("PowerPC delay-load tail merge is out of branch range");
    write32le(buf + 16, 0x48000000 | (disp & 0x03fffffc)); // b tailMerge
  }

  void getBaserels(std::vector<Baserel> *res) override {
    res->emplace_back(rva, IMAGE_REL_BASED_HIGHLOW);
    if (getPPCTocVA(ctx) != 0)
      res->emplace_back(rva + 4, IMAGE_REL_BASED_HIGHLOW);
    addPPCHaLoBaserels(res, rva + 8, imp->getRVA() + ctx.config.imageBase);
  }

  Defined *imp = nullptr;
  Chunk *tailMerge = nullptr;
  COFFLinkerContext &ctx;
};

// Calls __delayLoadHelper2(descriptor, IAT slot) through the helper's
// descriptor, preserving the argument registers r3-r10 and f1-f13, saving LR
// in its own frame (never clobbering caller's 8(r1) CfSavedRtoc) and saving/
// loading/restoring r2 across the helper call, then jumps through the returned
// function descriptor.
class TailMergeChunkPPC : public NonSectionCodeChunk {
public:
  static constexpr uint32_t frameSize = 200;
  static constexpr uint32_t gprSave = 56;
  static constexpr uint32_t fprSave = 88;
  static constexpr uint32_t lrSave = 196; // -4 below incoming r1
  static constexpr uint32_t prologSize = 12;
  static constexpr uint32_t epilogStart = 57 * 4;
  static constexpr uint32_t totalSize = 64 * 4;

  TailMergeChunkPPC(COFFLinkerContext &ctx, Chunk *d, Defined *h)
      : desc(d), helper(h), ctx(ctx) {
    setAlignment(4);
  }
  MachineTypes getMachine() const override { return IMAGE_FILE_MACHINE_POWERPC; }
  size_t getSize() const override { return totalSize; }

  std::vector<uint32_t> getCode() const {
    std::vector<uint32_t> code;
    code.push_back(0x7c0802a6);                      // mflr  r0
    code.push_back(0x9001fffc);                      // stw   r0, -4(r1)
    code.push_back(0x94210000 | (-frameSize & 0xffff)); // stwu r1, -frameSize(r1)
    for (uint32_t r = 3; r <= 10; ++r)               // stw   rN, save(r1)
      code.push_back(0x90010000 | r << 21 | (gprSave + (r - 3) * 4));
    for (uint32_t f = 1; f <= 13; ++f)               // stfd  fN, save(r1)
      code.push_back(0xd8010000 | f << 21 | (fprSave + (f - 1) * 8));
    code.push_back(0x7d846378);                      // mr    r4, r12
    code.push_back(0x3c600000);                      // lis   r3, desc@ha
    code.push_back(0x38630000);                      // addi  r3, r3, desc@l
    code.push_back(0x3d600000);                      // lis   r11, helper@ha
    code.push_back(0x396b0000);                      // addi  r11, r11, helper@l
    code.push_back(0x90410004);                      // stw   r2, 4(r1)
    code.push_back(0x800b0000);                      // lwz   r0, 0(r11)
    code.push_back(0x804b0004);                      // lwz   r2, 4(r11)
    code.push_back(0x7c0903a6);                      // mtctr r0
    code.push_back(0x4e800421);                      // bctrl
    code.push_back(0x80410004);                      // lwz   r2, 4(r1)
    code.push_back(0x7c6b1b78);                      // mr    r11, r3
    for (uint32_t r = 3; r <= 10; ++r)               // lwz   rN, save(r1)
      code.push_back(0x80010000 | r << 21 | (gprSave + (r - 3) * 4));
    for (uint32_t f = 1; f <= 13; ++f)               // lfd   fN, save(r1)
      code.push_back(0xc8010000 | f << 21 | (fprSave + (f - 1) * 8));
    code.push_back(0x80010000 | lrSave);             // lwz   r0, lrSave(r1)
    code.push_back(0x7c0803a6);                      // mtlr  r0
    code.push_back(0x38210000 | frameSize);          // addi  r1, r1, frameSize
    code.push_back(0x800b0000);                      // lwz   r0, 0(r11)
    code.push_back(0x804b0004);                      // lwz   r2, 4(r11)
    code.push_back(0x7c0903a6);                      // mtctr r0
    code.push_back(0x4e800420);                      // bctr
    assert(code.size() * 4 == totalSize);
    return code;
  }

  // Offset of "lis r3, desc@ha"; the helper's lis/addi pair follows it.
  static constexpr uint32_t descOffset = (3 + 8 + 13 + 1) * 4;

  void writeTo(uint8_t *buf) const override {
    std::vector<uint32_t> code = getCode();
    for (size_t i = 0; i != code.size(); ++i)
      write32le(buf + i * 4, code[i]);
    writePPCHaLo(buf + descOffset, desc->getRVA() + ctx.config.imageBase);
    if (helper)
      writePPCHaLo(buf + descOffset + 8, helper->getRVA() + ctx.config.imageBase);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    addPPCHaLoBaserels(res, rva + descOffset, desc->getRVA() + ctx.config.imageBase);
    if (helper)
      addPPCHaLoBaserels(res, rva + descOffset + 8, helper->getRVA() + ctx.config.imageBase);
  }

  Chunk *desc = nullptr;
  Defined *helper = nullptr;
  COFFLinkerContext &ctx;
};

// Legacy NT 4.0 PowerPC 20-byte RUNTIME_FUNCTION entry for TailMergeChunkPPC.
class TailMergePDataChunkPPC : public NonSectionChunk {
public:
  TailMergePDataChunkPPC(COFFLinkerContext &ctx, Chunk *tm)
      : ctx(ctx), tm(tm) {
    setAlignment(4);
  }
  size_t getSize() const override { return 20; }
  MachineTypes getMachine() const override {
    return IMAGE_FILE_MACHINE_POWERPC;
  }

  std::optional<uint64_t>
  getAbsolutePdataBegin(uint64_t imageBase) const override {
    return tm->getRVA() + imageBase;
  }

  void writeTo(uint8_t *buf) const override {
    uint32_t base = static_cast<uint32_t>(ctx.config.imageBase);
    uint32_t begin = tm->getRVA() + base;
    write32le(buf + 0, begin);
    write32le(buf + 4, begin + static_cast<uint32_t>(tm->getSize()));
    write32le(buf + 8, 0);
    write32le(buf + 12, 0);
    write32le(buf + 16, begin + TailMergeChunkPPC::prologSize);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    res->emplace_back(rva + 0, IMAGE_REL_BASED_HIGHLOW);
    res->emplace_back(rva + 4, IMAGE_REL_BASED_HIGHLOW);
    res->emplace_back(rva + 16, IMAGE_REL_BASED_HIGHLOW);
  }

  COFFLinkerContext &ctx;
  Chunk *tm;
};

// NTUW .xdata record describing TailMergeChunkPPC.
class TailMergeUnwindInfoPPCNTUW : public NonSectionChunk {
public:
  TailMergeUnwindInfoPPCNTUW() { setAlignment(4); }
  static constexpr uint32_t prologSlots = 5;
  static constexpr uint32_t epilogSlots = 3;
  static constexpr uint32_t recordSize =
      NTRISCWinEH::UnwindHeaderSize +
      prologSlots * NTRISCWinEH::UnwindCodeSize +
      NTRISCWinEH::EpilogScopeSize +
      epilogSlots * NTRISCWinEH::UnwindCodeSize;

  size_t getSize() const override { return recordSize; }
  MachineTypes getMachine() const override {
    return IMAGE_FILE_MACHINE_POWERPC;
  }

  void writeTo(uint8_t *buf) const override {
    using namespace NTRISCWinEH;
    auto encodeSmall = [](unsigned op, unsigned reg, int32_t imm) -> uint32_t {
      return (op & OpcodeMask) | ((reg & RegisterMask) << RegisterShift) |
             ((uint32_t(imm) & OperandMask) << OperandShift);
    };
    auto encodeExt = [](unsigned op, unsigned reg) -> uint32_t {
      return (op & OpcodeMask) | ((reg & RegisterMask) << RegisterShift);
    };
    memset(buf, 0, recordSize);
    write32le(buf + 0, UnwindMagic);
    write16le(buf + 4, UnwindHeaderSize);
    write32le(buf + 8, recordSize);
    write32le(buf + 12, 0);
    write32le(buf + 16, TailMergeChunkPPC::prologSize);
    write32le(buf + 20, 0);
    write16le(buf + 24, prologSlots);
    write16le(buf + 26, 1); // EpilogScopeCount
    write16le(buf + 28, epilogSlots);
    write16le(buf + 30, STATE_Integer);
    write32le(buf + 32, TailMergeChunkPPC::totalSize);

    uint8_t *p = buf + UnwindHeaderSize;
    // Prologue: mflr r0 (off 4), stw r0, -4(r1) (off 8), stwu r1, -200(r1) (off 12)
    write32le(p + 0, 4);
    write32le(p + 4, encodeExt(UOP_SPRFromGPR, SPR_LR));
    write32le(p + 8, 0); // r0
    write32le(p + 12, 0);
    write32le(p + 16, 8);
    write32le(p + 20, encodeExt(UOP_SaveSPR, SPR_LR));
    write32le(p + 24, static_cast<uint32_t>(-4));
    write32le(p + 28, 0);
    write32le(p + 32, 12);
    write32le(p + 36, encodeSmall(UOP_SetCFA, 1, TailMergeChunkPPC::frameSize));
    p += prologSlots * UnwindCodeSize;

    // Epilog scope: [epilogStart, totalSize), firstSlot=0, slots=3
    write32le(p + 0, TailMergeChunkPPC::epilogStart);
    write32le(p + 4, TailMergeChunkPPC::totalSize);
    write16le(p + 8, 0);
    write16le(p + 10, epilogSlots);
    write32le(p + 12, 0);
    p += EpilogScopeSize;

    // Epilogue: lwz r0,196(r1); mtlr r0 (rel off 8); addi r1,r1,200 (rel off 12)
    write32le(p + 0, 8);
    write32le(p + 4, encodeExt(UOP_SameSPR, SPR_LR));
    write32le(p + 8, 0);
    write32le(p + 12, 0);
    write32le(p + 16, 12);
    write32le(p + 20, encodeSmall(UOP_SetCFA, 1, 0));
  }
};

class TailMergePDataChunkPPCNTUW : public NonSectionChunk {
public:
  TailMergePDataChunkPPCNTUW(Chunk *tm, Chunk *unwind)
      : tm(tm), unwind(unwind) {
    setAlignment(4);
  }
  size_t getSize() const override { return 2 * sizeof(uint32_t); }
  MachineTypes getMachine() const override {
    return IMAGE_FILE_MACHINE_POWERPC;
  }
  void writeTo(uint8_t *buf) const override {
    write32le(buf + 0, tm->getRVA());
    write32le(buf + 4, unwind->getRVA());
  }

  Chunk *tm;
  Chunk *unwind;
};

// Windows NT Alpha (32-bit TASO and 64-bit) delay-load thunk.
// Loads the address of the IAT slot into $28 (at) and branches to the shared
// tail-merge stub.
class ThunkChunkAlpha : public NonSectionCodeChunk {
public:
  ThunkChunkAlpha(COFFLinkerContext &ctx, Defined *i, Chunk *tm,
                  MachineTypes machine)
      : imp(i), tailMerge(tm), ctx(ctx), machine(machine) {
    setAlignment(machine == IMAGE_FILE_MACHINE_ALPHA64 ? 8 : 4);
  }
  size_t getSize() const override {
    return machine == IMAGE_FILE_MACHINE_ALPHA64 ? 24 : 16;
  }
  MachineTypes getMachine() const override { return machine; }

  void writeTo(uint8_t *buf) const override {
    uint64_t va = imp->getRVA() + ctx.config.imageBase;
    int64_t disp =
        (int64_t(tailMerge->getRVA()) - int64_t(rva + 8) - 4) >> 2;
    if (!isInt<21>(disp))
      error("Alpha delay-load tail merge is out of branch range");
    uint32_t brInst = 0xc3e00000 | (uint32_t(disp) & 0x1fffff); // br $31, tm
    if (machine == IMAGE_FILE_MACHINE_ALPHA64) {
      write32le(buf + 0, 0xc3800000);  // br   $28, .+4
      write32le(buf + 4, 0xa79c000c);  // ldq  $28, 12($28)
      write32le(buf + 8, brInst);      // br   $31, tailMerge
      write32le(buf + 12, 0x2ffe0000); // unop
      write64le(buf + 16, va);
      return;
    }
    uint32_t va32 = static_cast<uint32_t>(va);
    write32le(buf + 0,
              0x279f0000 | (((va32 + 0x8000) >> 16) & 0xffff)); // ldah $28,hi($31)
    write32le(buf + 4, 0x239c0000 | (va32 & 0xffff));           // lda  $28,lo($28)
    write32le(buf + 8, brInst);                                 // br   $31,tm
    write32le(buf + 12, 0x2ffe0000);                            // unop
  }

  void getBaserels(std::vector<Baserel> *res) override {
    uint64_t va = imp->getRVA() + ctx.config.imageBase;
    if (machine == IMAGE_FILE_MACHINE_ALPHA64) {
      res->emplace_back(rva + 16, IMAGE_REL_BASED_DIR64);
      return;
    }
    uint32_t va32 = static_cast<uint32_t>(va);
    res->emplace_back(rva + 0, IMAGE_REL_BASED_HIGHADJ, va32 & 0xffff);
    res->emplace_back(rva + 4, IMAGE_REL_BASED_LOW);
  }

  Defined *imp = nullptr;
  Chunk *tailMerge = nullptr;
  COFFLinkerContext &ctx;
  MachineTypes machine;
};

// Calls __delayLoadHelper2(descriptor = $16, IAT slot = $17), preserving the
// argument registers $16-$21 and $f16-$f21 and return address $26, then
// tail-jumps through $27 to the resolved target returned in $0.
class TailMergeChunkAlpha : public NonSectionCodeChunk {
public:
  static constexpr uint32_t frameSize = 112; // 16-byte aligned
  static constexpr uint32_t gprSave = 8;
  static constexpr uint32_t fprSave = 56;
  static constexpr uint32_t prologSize = 8;
  static constexpr uint32_t descOffset = 15 * 4;
  static constexpr uint32_t helperOffset = 17 * 4;
  static constexpr uint32_t epilogStart = 33 * 4;
  static constexpr uint32_t codeSize = 36 * 4;
  static constexpr uint32_t totalSize64 = codeSize + 16;

  TailMergeChunkAlpha(COFFLinkerContext &ctx, Chunk *d, Defined *h,
                      MachineTypes machine)
      : desc(d), helper(h), ctx(ctx), machine(machine) {
    setAlignment(machine == IMAGE_FILE_MACHINE_ALPHA64 ? 8 : 4);
  }
  MachineTypes getMachine() const override { return machine; }
  size_t getSize() const override {
    return machine == IMAGE_FILE_MACHINE_ALPHA64 ? totalSize64 : codeSize;
  }

  void writeTo(uint8_t *buf) const override {
    std::vector<uint32_t> code;
    code.reserve(36);
    // Prologue: allocate frame and save $26 (ra) at 0($30) = CFA - 112.
    code.push_back((0x08u << 26) | (30u << 21) | (30u << 16) |
                   (static_cast<uint32_t>(-int32_t(frameSize)) & 0xffff)); // lda $30,-112($30)
    code.push_back((0x2du << 26) | (26u << 21) | (30u << 16));             // stq $26,0($30)
    for (uint32_t r = 16; r <= 21; ++r)
      code.push_back((0x2du << 26) | (r << 21) | (30u << 16) |
                     (gprSave + (r - 16) * 8));                            // stq $r,off($30)
    for (uint32_t f = 16; f <= 21; ++f)
      code.push_back((0x27u << 26) | (f << 21) | (30u << 16) |
                     (fprSave + (f - 16) * 8));                            // stt $f,off($30)
    code.push_back(0x47fc0411);                                            // bis $31,$28,$17
    uint64_t descVA = desc->getRVA() + ctx.config.imageBase;
    uint64_t helperVA = helper ? helper->getRVA() + ctx.config.imageBase : 0;
    if (machine == IMAGE_FILE_MACHINE_ALPHA64) {
      // [15] br $27, .+4 sets $27 = PC + 4 (offset 16*4 = 64).
      // Literal slots lie at codeSize (144) and codeSize + 8 (152).
      uint32_t descDisp = codeSize - 16 * 4;
      uint32_t helperDisp = codeSize + 8 - 16 * 4;
      code.push_back(0xc3600000);                                          // br  $27,.+4
      code.push_back((0x29u << 26) | (16u << 21) | (27u << 16) | descDisp); // ldq $16,80($27)
      code.push_back((0x29u << 26) | (27u << 21) | (27u << 16) | helperDisp); // ldq $27,88($27)
      code.push_back(0x6b5b4000);                                          // jsr $26,($27),0
      code.push_back(0x2ffe0000);                                          // unop
    } else {
      uint32_t d32 = static_cast<uint32_t>(descVA);
      uint32_t h32 = static_cast<uint32_t>(helperVA);
      code.push_back(0x261f0000 | (((d32 + 0x8000) >> 16) & 0xffff));      // ldah $16,hi($31)
      code.push_back(0x22100000 | (d32 & 0xffff));                         // lda  $16,lo($16)
      code.push_back(0x277f0000 | (((h32 + 0x8000) >> 16) & 0xffff));      // ldah $27,hi($31)
      code.push_back(0x237b0000 | (h32 & 0xffff));                         // lda  $27,lo($27)
      code.push_back(0x6b5b4000);                                          // jsr  $26,($27),0
    }
    code.push_back(0x47e0041b);                                            // bis $31,$0,$27
    for (uint32_t r = 16; r <= 21; ++r)
      code.push_back((0x29u << 26) | (r << 21) | (30u << 16) |
                     (gprSave + (r - 16) * 8));                            // ldq $r,off($30)
    for (uint32_t f = 16; f <= 21; ++f)
      code.push_back((0x23u << 26) | (f << 21) | (30u << 16) |
                     (fprSave + (f - 16) * 8));                            // ldt $f,off($30)
    // Epilogue (starts at epilogStart = 33 * 4):
    code.push_back((0x29u << 26) | (26u << 21) | (30u << 16));             // ldq $26,0($30)
    code.push_back((0x08u << 26) | (30u << 21) | (30u << 16) | frameSize); // lda $30,112($30)
    code.push_back(0x6bfb0000);                                            // jmp $31,($27),0
    assert(code.size() * 4 == codeSize);
    for (size_t i = 0; i != code.size(); ++i)
      write32le(buf + i * 4, code[i]);
    if (machine == IMAGE_FILE_MACHINE_ALPHA64) {
      write64le(buf + codeSize, descVA);
      write64le(buf + codeSize + 8, helperVA);
    }
  }

  void getBaserels(std::vector<Baserel> *res) override {
    if (machine == IMAGE_FILE_MACHINE_ALPHA64) {
      res->emplace_back(rva + codeSize, IMAGE_REL_BASED_DIR64);
      if (helper)
        res->emplace_back(rva + codeSize + 8, IMAGE_REL_BASED_DIR64);
      return;
    }
    uint32_t d32 = static_cast<uint32_t>(desc->getRVA() + ctx.config.imageBase);
    res->emplace_back(rva + descOffset, IMAGE_REL_BASED_HIGHADJ, d32 & 0xffff);
    res->emplace_back(rva + descOffset + 4, IMAGE_REL_BASED_LOW);
    if (helper) {
      uint32_t h32 =
          static_cast<uint32_t>(helper->getRVA() + ctx.config.imageBase);
      res->emplace_back(rva + helperOffset, IMAGE_REL_BASED_HIGHADJ,
                        h32 & 0xffff);
      res->emplace_back(rva + helperOffset + 4, IMAGE_REL_BASED_LOW);
    }
  }

  Chunk *desc = nullptr;
  Defined *helper = nullptr;
  COFFLinkerContext &ctx;
  MachineTypes machine;
};

// Legacy NT 4.0 Alpha32 (20-byte) and Alpha64 (40-byte) RUNTIME_FUNCTION entry
// for TailMergeChunkAlpha.
class TailMergePDataChunkAlpha : public NonSectionChunk {
public:
  TailMergePDataChunkAlpha(COFFLinkerContext &ctx, Chunk *tm,
                           MachineTypes machine)
      : ctx(ctx), tm(tm), machine(machine) {
    setAlignment(machine == IMAGE_FILE_MACHINE_ALPHA64 ? 8 : 4);
  }
  size_t getSize() const override {
    return machine == IMAGE_FILE_MACHINE_ALPHA64 ? 40 : 20;
  }
  MachineTypes getMachine() const override { return machine; }

  std::optional<uint64_t>
  getAbsolutePdataBegin(uint64_t imageBase) const override {
    return tm->getRVA() + imageBase;
  }

  void writeTo(uint8_t *buf) const override {
    uint64_t begin = tm->getRVA() + ctx.config.imageBase;
    if (machine == IMAGE_FILE_MACHINE_ALPHA64) {
      write64le(buf + 0, begin);
      write64le(buf + 8, begin + TailMergeChunkAlpha::codeSize);
      write64le(buf + 16, 0);
      write64le(buf + 24, 0);
      write64le(buf + 32, begin + TailMergeChunkAlpha::prologSize);
      return;
    }
    uint32_t begin32 = static_cast<uint32_t>(begin);
    write32le(buf + 0, begin32);
    write32le(buf + 4, begin32 + TailMergeChunkAlpha::codeSize);
    write32le(buf + 8, 0);
    write32le(buf + 12, 0);
    write32le(buf + 16, begin32 + TailMergeChunkAlpha::prologSize);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    if (machine == IMAGE_FILE_MACHINE_ALPHA64) {
      res->emplace_back(rva + 0, IMAGE_REL_BASED_DIR64);
      res->emplace_back(rva + 8, IMAGE_REL_BASED_DIR64);
      res->emplace_back(rva + 32, IMAGE_REL_BASED_DIR64);
      return;
    }
    res->emplace_back(rva + 0, IMAGE_REL_BASED_HIGHLOW);
    res->emplace_back(rva + 4, IMAGE_REL_BASED_HIGHLOW);
    res->emplace_back(rva + 16, IMAGE_REL_BASED_HIGHLOW);
  }

  COFFLinkerContext &ctx;
  Chunk *tm;
  MachineTypes machine;
};

// NTUW .xdata record describing TailMergeChunkAlpha.
class TailMergeUnwindInfoAlphaNTUW : public NonSectionChunk {
public:
  explicit TailMergeUnwindInfoAlphaNTUW(MachineTypes machine)
      : machine(machine) {
    setAlignment(4);
  }
  static constexpr uint32_t prologSlots = 2;
  static constexpr uint32_t epilogSlots = 2;
  static constexpr uint32_t recordSize =
      NTRISCWinEH::UnwindHeaderSize +
      prologSlots * NTRISCWinEH::UnwindCodeSize +
      NTRISCWinEH::EpilogScopeSize +
      epilogSlots * NTRISCWinEH::UnwindCodeSize;

  size_t getSize() const override { return recordSize; }
  MachineTypes getMachine() const override { return machine; }

  void writeTo(uint8_t *buf) const override {
    using namespace NTRISCWinEH;
    auto encodeSmall = [](unsigned op, unsigned reg, int32_t imm) -> uint32_t {
      return (op & OpcodeMask) | ((reg & RegisterMask) << RegisterShift) |
             ((uint32_t(imm) & OperandMask) << OperandShift);
    };
    memset(buf, 0, recordSize);
    write32le(buf + 0, UnwindMagic);
    write16le(buf + 4, UnwindHeaderSize);
    write32le(buf + 8, recordSize);
    write32le(buf + 12, 0);
    write32le(buf + 16, TailMergeChunkAlpha::prologSize);
    write32le(buf + 20, 0);
    write16le(buf + 24, prologSlots);
    write16le(buf + 26, 1); // EpilogScopeCount
    write16le(buf + 28, epilogSlots);
    write16le(buf + 30, STATE_Integer);
    write32le(buf + 32, TailMergeChunkAlpha::codeSize);

    uint8_t *p = buf + UnwindHeaderSize;
    // Prologue: lda $30, -112($30) (off 4); stq $26, 0($30) == CFA - 112 (off 8)
    write32le(p + 0, 4);
    write32le(p + 4,
              encodeSmall(UOP_SetCFA, 30, TailMergeChunkAlpha::frameSize));
    write32le(p + 8, 8);
    write32le(p + 12, encodeSmall(UOP_SaveGPR, 26,
                                  -int32_t(TailMergeChunkAlpha::frameSize)));
    p += prologSlots * UnwindCodeSize;

    // Epilog scope: [epilogStart, codeSize), firstSlot=0, slots=2
    write32le(p + 0, TailMergeChunkAlpha::epilogStart);
    write32le(p + 4, TailMergeChunkAlpha::codeSize);
    write16le(p + 8, 0);
    write16le(p + 10, epilogSlots);
    write32le(p + 12, 0);
    p += EpilogScopeSize;

    // Epilogue: ldq $26, 0($30) (rel off 4); lda $30, 112($30) (rel off 8); jmp
    write32le(p + 0, 4);
    write32le(p + 4, encodeSmall(UOP_SameGPR, 26, 0));
    write32le(p + 8, 8);
    write32le(p + 12, encodeSmall(UOP_SetCFA, 30, 0));
  }

  MachineTypes machine;
};

class TailMergePDataChunkAlphaNTUW : public NonSectionChunk {
public:
  TailMergePDataChunkAlphaNTUW(Chunk *tm, Chunk *unwind, MachineTypes machine)
      : tm(tm), unwind(unwind), machine(machine) {
    setAlignment(4);
  }
  size_t getSize() const override { return 2 * sizeof(uint32_t); }
  MachineTypes getMachine() const override { return machine; }
  void writeTo(uint8_t *buf) const override {
    write32le(buf + 0, tm->getRVA());
    write32le(buf + 4, unwind->getRVA());
  }

  Chunk *tm;
  Chunk *unwind;
  MachineTypes machine;
};

// Windows NT MIPS delay-load thunk.
// Loads the address of the IAT slot into $t0 ($8) and jumps to the shared
// tail-merge stub.
class ThunkChunkMIPS : public NonSectionCodeChunk {
public:
  ThunkChunkMIPS(COFFLinkerContext &ctx, Defined *i, Chunk *tm)
      : imp(i), tailMerge(tm), ctx(ctx) {
    setAlignment(4);
  }
  size_t getSize() const override { return 16; }
  MachineTypes getMachine() const override { return IMAGE_FILE_MACHINE_R4000; }

  void writeTo(uint8_t *buf) const override {
    uint32_t base = static_cast<uint32_t>(ctx.config.imageBase);
    uint32_t impVA = imp->getRVA() + base;
    uint32_t tmVA = tailMerge->getRVA() + base;
    uint32_t pcPlus4 = rva + 12 + base;
    if ((pcPlus4 & 0xf0000000u) != (tmVA & 0xf0000000u))
      error("MIPS delay-load tail merge crosses 256 MB segment boundary");
    write32le(buf + 0,
              0x3c080000 | (((impVA + 0x8000) >> 16) & 0xffff)); // lui $t0, hi
    write32le(buf + 4, 0x25080000 | (impVA & 0xffff));           // addiu $t0,$t0,lo
    write32le(buf + 8, 0x08000000 | ((tmVA >> 2) & 0x03ffffff)); // j tailMerge
    write32le(buf + 12, 0x00000000);                             // nop
  }

  void getBaserels(std::vector<Baserel> *res) override {
    uint32_t impVA =
        static_cast<uint32_t>(imp->getRVA() + ctx.config.imageBase);
    res->emplace_back(rva + 0, IMAGE_REL_BASED_HIGHADJ, impVA & 0xffff);
    res->emplace_back(rva + 4, IMAGE_REL_BASED_LOW);
    res->emplace_back(rva + 8, IMAGE_REL_BASED_MIPS_JMPADDR);
  }

  Defined *imp = nullptr;
  Chunk *tailMerge = nullptr;
  COFFLinkerContext &ctx;
};

// Calls __delayLoadHelper2(descriptor = $a0, IAT slot = $a1) preserving the
// O32 argument registers $a0-$a3 and $f12/$f14 plus $ra, then tail-jumps to
// the target returned in $v0.
class TailMergeChunkMIPS : public NonSectionCodeChunk {
public:
  static constexpr uint32_t frameSize = 56; // 8-byte aligned
  static constexpr uint32_t raSave = 48;    // CFA - 8
  static constexpr uint32_t prologSize = 8;
  static constexpr uint32_t descOffset = 9 * 4;
  static constexpr uint32_t helperOffset = 11 * 4;
  static constexpr uint32_t epilogStart = 22 * 4;
  static constexpr uint32_t totalSize = 26 * 4;

  TailMergeChunkMIPS(COFFLinkerContext &ctx, Chunk *d, Defined *h)
      : desc(d), helper(h), ctx(ctx) {
    setAlignment(4);
  }
  MachineTypes getMachine() const override { return IMAGE_FILE_MACHINE_R4000; }
  size_t getSize() const override { return totalSize; }

  void writeTo(uint8_t *buf) const override {
    uint32_t base = static_cast<uint32_t>(ctx.config.imageBase);
    uint32_t descVA = desc->getRVA() + base;
    uint32_t helperVA = helper ? helper->getRVA() + base : 0;
    std::vector<uint32_t> code;
    code.reserve(26);
    // Prologue: allocate O32 frame and save $ra at 48($sp) = CFA - 8.
    code.push_back(0x27bd0000 |
                   (static_cast<uint32_t>(-int32_t(frameSize)) & 0xffff)); // addiu $sp,$sp,-56
    code.push_back(0xafbf0000 | raSave);                                   // sw $ra, 48($sp)
    // Save integer and floating-point argument registers.
    code.push_back(0xafa40010);                                            // sw $a0, 16($sp)
    code.push_back(0xafa50014);                                            // sw $a1, 20($sp)
    code.push_back(0xafa60018);                                            // sw $a2, 24($sp)
    code.push_back(0xafa7001c);                                            // sw $a3, 28($sp)
    code.push_back(0xf7ac0020);                                            // sdc1 $f12, 32($sp)
    code.push_back(0xf7ae0028);                                            // sdc1 $f14, 40($sp)
    // Call __delayLoadHelper2(desc, &__imp_x).
    code.push_back(0x01002825);                                            // move $a1, $t0
    code.push_back(0x3c040000 | (((descVA + 0x8000) >> 16) & 0xffff));     // lui $a0, hi(desc)
    code.push_back(0x24840000 | (descVA & 0xffff));                        // addiu $a0,$a0,lo
    code.push_back(0x3c090000 | (((helperVA + 0x8000) >> 16) & 0xffff));   // lui $t1, hi(helper)
    code.push_back(0x25290000 | (helperVA & 0xffff));                      // addiu $t1,$t1,lo
    code.push_back(0x0120f809);                                            // jalr $ra, $t1
    code.push_back(0x00000000);                                            // nop
    code.push_back(0x00404025);                                            // move $t0, $v0
    // Restore argument registers.
    code.push_back(0x8fa40010);                                            // lw $a0, 16($sp)
    code.push_back(0x8fa50014);                                            // lw $a1, 20($sp)
    code.push_back(0x8fa60018);                                            // lw $a2, 24($sp)
    code.push_back(0x8fa7001c);                                            // lw $a3, 28($sp)
    code.push_back(0xd7ac0020);                                            // ldc1 $f12, 32($sp)
    code.push_back(0xd7ae0028);                                            // ldc1 $f14, 40($sp)
    // Epilogue (starts at epilogStart = 22 * 4):
    code.push_back(0x8fbf0000 | raSave);                                   // lw $ra, 48($sp)
    code.push_back(0x27bd0000 | frameSize);                                // addiu $sp,$sp,56
    code.push_back(0x01000008);                                            // jr $t0
    code.push_back(0x00000000);                                            // nop
    assert(code.size() * 4 == totalSize);
    for (size_t i = 0; i != code.size(); ++i)
      write32le(buf + i * 4, code[i]);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    uint32_t base = static_cast<uint32_t>(ctx.config.imageBase);
    uint32_t descVA = desc->getRVA() + base;
    res->emplace_back(rva + descOffset, IMAGE_REL_BASED_HIGHADJ,
                      descVA & 0xffff);
    res->emplace_back(rva + descOffset + 4, IMAGE_REL_BASED_LOW);
    if (helper) {
      uint32_t helperVA = helper->getRVA() + base;
      res->emplace_back(rva + helperOffset, IMAGE_REL_BASED_HIGHADJ,
                        helperVA & 0xffff);
      res->emplace_back(rva + helperOffset + 4, IMAGE_REL_BASED_LOW);
    }
  }

  Chunk *desc = nullptr;
  Defined *helper = nullptr;
  COFFLinkerContext &ctx;
};

// Legacy NT 4.0 MIPS 20-byte RUNTIME_FUNCTION entry for TailMergeChunkMIPS.
class TailMergePDataChunkMIPS : public NonSectionChunk {
public:
  TailMergePDataChunkMIPS(COFFLinkerContext &ctx, Chunk *tm)
      : ctx(ctx), tm(tm) {
    setAlignment(4);
  }
  size_t getSize() const override { return 20; }
  MachineTypes getMachine() const override { return IMAGE_FILE_MACHINE_R4000; }

  std::optional<uint64_t>
  getAbsolutePdataBegin(uint64_t imageBase) const override {
    return tm->getRVA() + imageBase;
  }

  void writeTo(uint8_t *buf) const override {
    uint32_t base = static_cast<uint32_t>(ctx.config.imageBase);
    uint32_t begin = tm->getRVA() + base;
    write32le(buf + 0, begin);
    write32le(buf + 4, begin + static_cast<uint32_t>(tm->getSize()));
    write32le(buf + 8, 0);
    write32le(buf + 12, 0);
    write32le(buf + 16, begin + TailMergeChunkMIPS::prologSize);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    res->emplace_back(rva + 0, IMAGE_REL_BASED_HIGHLOW);
    res->emplace_back(rva + 4, IMAGE_REL_BASED_HIGHLOW);
    res->emplace_back(rva + 16, IMAGE_REL_BASED_HIGHLOW);
  }

  COFFLinkerContext &ctx;
  Chunk *tm;
};

// NTUW .xdata record describing TailMergeChunkMIPS.
class TailMergeUnwindInfoMIPSNTUW : public NonSectionChunk {
public:
  TailMergeUnwindInfoMIPSNTUW() { setAlignment(4); }
  static constexpr uint32_t prologSlots = 2;
  static constexpr uint32_t epilogSlots = 2;
  static constexpr uint32_t recordSize =
      NTRISCWinEH::UnwindHeaderSize +
      prologSlots * NTRISCWinEH::UnwindCodeSize +
      NTRISCWinEH::EpilogScopeSize +
      epilogSlots * NTRISCWinEH::UnwindCodeSize;

  size_t getSize() const override { return recordSize; }
  MachineTypes getMachine() const override { return IMAGE_FILE_MACHINE_R4000; }

  void writeTo(uint8_t *buf) const override {
    using namespace NTRISCWinEH;
    auto encodeSmall = [](unsigned op, unsigned reg, int32_t imm) -> uint32_t {
      return (op & OpcodeMask) | ((reg & RegisterMask) << RegisterShift) |
             ((uint32_t(imm) & OperandMask) << OperandShift);
    };
    memset(buf, 0, recordSize);
    write32le(buf + 0, UnwindMagic);
    write16le(buf + 4, UnwindHeaderSize);
    write32le(buf + 8, recordSize);
    write32le(buf + 12, 0);
    write32le(buf + 16, TailMergeChunkMIPS::prologSize);
    write32le(buf + 20, 0);
    write16le(buf + 24, prologSlots);
    write16le(buf + 26, 1); // EpilogScopeCount
    write16le(buf + 28, epilogSlots);
    write16le(buf + 30, STATE_Integer);
    write32le(buf + 32, TailMergeChunkMIPS::totalSize);

    uint8_t *p = buf + UnwindHeaderSize;
    // Prologue: addiu $sp, $sp, -56 (off 4); sw $ra, 48($sp) == CFA - 8 (off 8)
    write32le(p + 0, 4);
    write32le(p + 4,
              encodeSmall(UOP_SetCFA, 29, TailMergeChunkMIPS::frameSize));
    write32le(p + 8, 8);
    write32le(p + 12,
              encodeSmall(UOP_SaveGPR, 31,
                          int32_t(TailMergeChunkMIPS::raSave) -
                              int32_t(TailMergeChunkMIPS::frameSize)));
    p += prologSlots * UnwindCodeSize;

    // Epilog scope: [epilogStart, totalSize), firstSlot=0, slots=2
    write32le(p + 0, TailMergeChunkMIPS::epilogStart);
    write32le(p + 4, TailMergeChunkMIPS::totalSize);
    write16le(p + 8, 0);
    write16le(p + 10, epilogSlots);
    write32le(p + 12, 0);
    p += EpilogScopeSize;

    // Epilogue: lw $ra, 48($sp) (rel off 4); addiu $sp, $sp, 56 (rel off 8); jr $t0; nop
    write32le(p + 0, 4);
    write32le(p + 4, encodeSmall(UOP_SameGPR, 31, 0));
    write32le(p + 8, 8);
    write32le(p + 12, encodeSmall(UOP_SetCFA, 29, 0));
  }
};

class TailMergePDataChunkMIPSNTUW : public NonSectionChunk {
public:
  TailMergePDataChunkMIPSNTUW(Chunk *tm, Chunk *unwind)
      : tm(tm), unwind(unwind) {
    setAlignment(4);
  }
  size_t getSize() const override { return 2 * sizeof(uint32_t); }
  MachineTypes getMachine() const override { return IMAGE_FILE_MACHINE_R4000; }
  void writeTo(uint8_t *buf) const override {
    write32le(buf + 0, tm->getRVA());
    write32le(buf + 4, unwind->getRVA());
  }

  Chunk *tm;
  Chunk *unwind;
};

class TailMergeChunkRISCV64 : public NonSectionCodeChunk {
public:
  TailMergeChunkRISCV64(Chunk *d, Defined *h) : desc(d), helper(h) {
    setAlignment(4);
  }
  size_t getSize() const override { return sizeof(tailMergeRISCV64); }
  MachineTypes getMachine() const override { return RISCV64; }

  void writeTo(uint8_t *buf) const override {
    memcpy(buf, tailMergeRISCV64, sizeof(tailMergeRISCV64));
    applyRISCVPCRelPair(buf + 76, int64_t(desc->getRVA()) - rva - 76,
                        "delay import descriptor");
    if (helper)
      applyRISCVPCRelPair(buf + 84, int64_t(helper->getRVA()) - rva - 84,
                          "delay import helper");
  }

  Chunk *desc = nullptr;
  Defined *helper = nullptr;
};

// RVUW .xdata record describing TailMergeChunkRISCV64.
class TailMergeUnwindInfoRISCV64 : public NonSectionChunk {
public:
  TailMergeUnwindInfoRISCV64() { setAlignment(4); }
  static constexpr uint32_t prologSlots = 2;
  static constexpr uint32_t epilogSlots = 2;
  static constexpr uint32_t recordSize =
      RISCVWinEH::UnwindHeaderSize +
      prologSlots * RISCVWinEH::UnwindCodeSize +
      RISCVWinEH::EpilogScopeSize +
      epilogSlots * RISCVWinEH::UnwindCodeSize;

  size_t getSize() const override { return recordSize; }
  MachineTypes getMachine() const override { return RISCV64; }

  void writeTo(uint8_t *buf) const override {
    using namespace RISCVWinEH;
    auto encodeSmall = [](unsigned op, unsigned reg, int32_t imm) -> uint32_t {
      return (op & OpcodeMask) | ((reg & RegisterMask) << RegisterShift) |
             ((uint32_t(imm) & OperandMask) << OperandShift);
    };
    memset(buf, 0, recordSize);
    write32le(buf + 0, UnwindMagic);
    write16le(buf + 4, UnwindHeaderSize);
    write32le(buf + 8, recordSize);
    write32le(buf + 12, 0);
    write32le(buf + 16, 8); // PrologEndOffset: addi sp,-144; sd ra,64(sp)
    write32le(buf + 20, 0);
    write16le(buf + 24, prologSlots);
    write16le(buf + 26, 1); // EpilogScopeCount
    write16le(buf + 28, epilogSlots);
    write16le(buf + 30, STATE_Integer);

    uint8_t *p = buf + UnwindHeaderSize;
    // Prologue: addi sp, sp, -144 (off 4); sd ra, 64(sp) == CFA - 80 (off 8)
    write32le(p + 0, 4);
    write32le(p + 4, encodeSmall(UOP_SetCFA, 2, 144));
    write32le(p + 8, 8);
    write32le(p + 12, encodeSmall(UOP_SaveGPR, 1, -80));
    p += prologSlots * UnwindCodeSize;

    // Epilog scope: [160, 172), firstSlot=0, slots=2
    static_assert(sizeof(tailMergeRISCV64) == 172,
                  "tailMergeUnwindInfoRISCV64 describes 43 instructions");
    write32le(p + 0, 160);
    write32le(p + 4, sizeof(tailMergeRISCV64));
    write16le(p + 8, 0);
    write16le(p + 10, epilogSlots);
    write32le(p + 12, 0);
    p += EpilogScopeSize;

    // Epilogue: ld ra, 64(sp) (rel off 4); addi sp, sp, 144 (rel off 8); jr t1
    write32le(p + 0, 4);
    write32le(p + 4, encodeSmall(UOP_SameGPR, 1, 0));
    write32le(p + 8, 8);
    write32le(p + 12, encodeSmall(UOP_SetCFA, 2, 0));
  }
};

class TailMergePDataChunkRISCV64 : public NonSectionChunk {
public:
  TailMergePDataChunkRISCV64(Chunk *tm, Chunk *unwind)
      : tm(tm), unwind(unwind) {
    setAlignment(4);
  }
  size_t getSize() const override { return 3 * sizeof(uint32_t); }
  MachineTypes getMachine() const override { return RISCV64; }
  void writeTo(uint8_t *buf) const override {
    write32le(buf + 0, tm->getRVA());
    write32le(buf + 4, tm->getRVA() + tm->getSize());
    write32le(buf + 8, unwind->getRVA());
  }

  Chunk *tm;
  Chunk *unwind;
};

// Windows IA-64 per-import delay-load thunk (1 bundle = 16 bytes):
//   { .mib  nop.m 0; addl r2 = @gprel(DelayIATEntry), gp;
//           br.cond.sptk.few TailMerge ;; }
class ThunkChunkIA64 : public NonSectionCodeChunk {
public:
  ThunkChunkIA64(COFFLinkerContext &ctx, Defined *i, Chunk *tm)
      : imp(i), tailMerge(tm), ctx(ctx) {
    setAlignment(16);
  }
  size_t getSize() const override { return 16; }
  MachineTypes getMachine() const override {
    return IMAGE_FILE_MACHINE_IA64;
  }

  void writeTo(uint8_t *buf) const override {
    if (!ctx.ia64GlobalPointerRVA) {
      error("IA-64 delay-load thunk without global pointer");
      return;
    }
    int64_t gpDelta = static_cast<int64_t>(imp->getRVA()) -
                      static_cast<int64_t>(*ctx.ia64GlobalPointerRVA);
    if (!isInt<22>(gpDelta)) {
      error("IA-64 delay-load thunk GP-relative offset out of range");
      return;
    }
    int64_t brDisp =
        static_cast<int64_t>(tailMerge->getRVA()) - static_cast<int64_t>(rva);
    if ((brDisp & 0xF) != 0 || !isInt<25>(brDisp)) {
      error("IA-64 delay-load tail merge is out of branch range");
      return;
    }
    uint64_t addlR2 =
        patchIA64Imm22((9ULL << 37) | (1ULL << 20) | (2ULL << 6),
                       static_cast<uint64_t>(gpDelta));
    uint64_t brTm = patchIA64PCRel21B(
        4ULL << 37, static_cast<uint64_t>(brDisp >> 4) & 0x1FFFFFULL);
    packIA64Bundle(buf, 0x11, IA64NopM, addlR2, brTm);
  }

  Defined *imp = nullptr;
  Chunk *tailMerge = nullptr;
  COFFLinkerContext &ctx;
};

// Windows IA-64 16-byte Plabel for a delay-load thunk in .rdata:
// { ThunkVA, GP_VA }. Delay-load IAT entries initially point to this Plabel.
class DelayPlabelChunkIA64 : public NonSectionChunk {
public:
  DelayPlabelChunkIA64(COFFLinkerContext &ctx, Chunk *thunk)
      : thunk(thunk), ctx(ctx) {
    setAlignment(16);
  }
  size_t getSize() const override { return 16; }
  MachineTypes getMachine() const override {
    return IMAGE_FILE_MACHINE_IA64;
  }

  void writeTo(uint8_t *buf) const override {
    write64le(buf + 0, thunk->getRVA() + ctx.config.imageBase);
    uint64_t gpVA = 0;
    if (ctx.ia64GlobalPointerRVA)
      gpVA = *ctx.ia64GlobalPointerRVA + ctx.config.imageBase;
    else if (ctx.ia64GpSym)
      gpVA = ctx.ia64GpSym->getRVA() + ctx.config.imageBase;
    write64le(buf + 8, gpVA);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    res->emplace_back(rva + 0, IMAGE_REL_BASED_DIR64);
    if (ctx.ia64GpSym || ctx.ia64GlobalPointerRVA)
      res->emplace_back(rva + 8, IMAGE_REL_BASED_DIR64);
  }

  Chunk *thunk;
  const COFFLinkerContext &ctx;
};

// Windows IA-64 delay-load tail-merge helper (17 bundles = 272 bytes).
// Preserves in0..in7 via RSE alloc, saves b0/gp, spills f8..f15 to a 128-byte
// stack frame, invokes __delayLoadHelper2(pDelayDescr, pDelayIATEntry) through
// its Plabel, restores f8..f15/sp/ar.pfs/b0/gp, and tail-branches through the
// returned Plabel in r8.
class TailMergeChunkIA64 : public NonSectionCodeChunk {
public:
  static constexpr uint32_t totalSize = 17 * 16;

  TailMergeChunkIA64(COFFLinkerContext &ctx, Chunk *d, Defined *h)
      : desc(d), helper(h), ctx(ctx) {
    setAlignment(16);
  }
  size_t getSize() const override { return totalSize; }
  MachineTypes getMachine() const override {
    return IMAGE_FILE_MACHINE_IA64;
  }

  void writeTo(uint8_t *buf) const override {
    auto encAdds = [](uint64_t r1, int64_t imm14, uint64_t r3) {
      return patchIA64Imm14(
          (8ULL << 37) | (2ULL << 34) | (r3 << 20) | (r1 << 6),
          static_cast<uint64_t>(imm14));
    };
    auto encMovl = [](uint8_t *dst, uint64_t s0, uint64_t r1, uint64_t va) {
      uint64_t s1 = 0;
      uint64_t s2 = (6ULL << 37) | (r1 << 6);
      patchIA64Imm64(s1, s2, va);
      packIA64Bundle(dst, 0x05, s0, s1, s2);
    };

    // Bundle 0 (.mii ;;): alloc r40=ar.pfs,12,0,2,0; mov r41=b0; adds sp=-128,sp ;;
    // Stacked locals: r32..r39 = in0..in7, r40 = ar.pfs, r41 = b0, r42 = gp,
    //                 r43 = incoming r8 (hidden sret ptr); out0 = r44, out1 = r45.
    packIA64Bundle(buf + 0x00, 0x01, 0x02c00c1ca00ULL, 0x00188000a40ULL,
                   encAdds(12, -128, 12));
    // Bundle 1 (.mlx ;;): mov r42=gp; movl r44=VA(desc) ;;
    encMovl(buf + 0x10, encAdds(42, 0, 1), 44,
            desc->getRVA() + ctx.config.imageBase);
    // Bundle 2 (.mlx ;;): mov r45=r2; movl r14=VA(helper) ;;
    uint64_t helperVA = 0;
    if (helper) {
      if (auto *abs = dyn_cast<DefinedAbsolute>(helper))
        helperVA = abs->getVA();
      else
        helperVA = helper->getRVA() + ctx.config.imageBase;
    }
    encMovl(buf + 0x20, encAdds(45, 0, 2), 14, helperVA);
    // Bundle 3 (.mfi ;;): adds r3=16,sp; nop.f 0; adds r31=32,sp ;;
    packIA64Bundle(buf + 0x30, 0x0D, encAdds(3, 16, 12), IA64NopF,
                   encAdds(31, 32, 12));
    // Bundles 4..7 (.mmi ;;): spill f8..f15 via stf.spill [r3/r31], 32
    // Bundle 4 also preserves incoming r8 (hidden sret pointer) in r43.
    packIA64Bundle(buf + 0x40, 0x09, 0x0eec0310800ULL, 0x0eec1f12800ULL,
                   encAdds(43, 0, 8));
    packIA64Bundle(buf + 0x50, 0x09, 0x0eec0314800ULL, 0x0eec1f16800ULL,
                   IA64NopI);
    packIA64Bundle(buf + 0x60, 0x09, 0x0eec0318800ULL, 0x0eec1f1a800ULL,
                   IA64NopI);
    packIA64Bundle(buf + 0x70, 0x09, 0x0eec031c800ULL, 0x0eec1f1e800ULL,
                   IA64NopI);
    // Bundle 8 (.m;mi ;;): ld8 r15=[r14],8 ;; ld8 gp=[r14]; mov b6=r15 ;;
    packIA64Bundle(buf + 0x80, 0x0B, 0x0a0c0e103c0ULL, 0x080c0e00040ULL,
                   0x00e0011e180ULL);
    // Bundle 9 (.mmb ;;): nop.m 0; nop.m 0; br.call.sptk.many b0=b6 ;;
    packIA64Bundle(buf + 0x90, 0x19, IA64NopM, IA64NopM, 0x0210000d000ULL);
    // Bundle 10 (.mmi ;;): mov gp=r42; adds r3=16,sp; adds r31=32,sp ;;
    packIA64Bundle(buf + 0xA0, 0x09, encAdds(1, 0, 42), encAdds(3, 16, 12),
                   encAdds(31, 32, 12));
    // Bundles 11..13 (.mmi ;;): restore f8..f13 via ldf.fill
    // Bundle 11 copies returned Plabel VA (r8) into r14; Bundle 12 restores r8.
    packIA64Bundle(buf + 0xB0, 0x09, 0x0e6c0340200ULL, 0x0e6c1f40240ULL,
                   encAdds(14, 0, 8));
    packIA64Bundle(buf + 0xC0, 0x09, 0x0e6c0340280ULL, 0x0e6c1f402c0ULL,
                   encAdds(8, 0, 43));
    packIA64Bundle(buf + 0xD0, 0x09, 0x0e6c0340300ULL, 0x0e6c1f40340ULL,
                   IA64NopI);
    // Bundle 14 (.mmi ;;): restore f14..f15; adds sp=128,sp ;;
    packIA64Bundle(buf + 0xE0, 0x09, 0x0e6c0340380ULL, 0x0e6c1f403c0ULL,
                   encAdds(12, 128, 12));
    // Bundle 15 (.mii ;;): ld8 r2=[r14],8; mov.i ar.pfs=r40; mov.ret b0=r41 ;;
    packIA64Bundle(buf + 0xF0, 0x01, 0x0a0c0e10080ULL, 0x00154050000ULL,
                   0x00e00552000ULL);
    // Bundle 16 (.mib ;;): ld8 gp=[r14]; mov b6=r2; br.cond.sptk.many b6 ;;
    packIA64Bundle(buf + 0x100, 0x11, 0x080c0e00040ULL, 0x00e00104180ULL,
                   0x0010000d000ULL);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    res->emplace_back(rva + 0x10 + 1, IMAGE_REL_BASED_IA64_IMM64);
    if (helper && !isa<DefinedAbsolute>(helper))
      res->emplace_back(rva + 0x20 + 1, IMAGE_REL_BASED_IA64_IMM64);
  }

  Chunk *desc = nullptr;
  Defined *helper = nullptr;
  COFFLinkerContext &ctx;
};

// Windows IA-64 Version 3 .xdata unwind record describing TailMergeChunkIA64.
class TailMergeUnwindInfoIA64 : public NonSectionChunk {
public:
  TailMergeUnwindInfoIA64() { setAlignment(8); }
  size_t getSize() const override { return 24; }
  MachineTypes getMachine() const override {
    return IMAGE_FILE_MACHINE_IA64;
  }

  void writeTo(uint8_t *buf) const override {
    memset(buf, 0, getSize());
    // Windows IA-64 Version 3 .xdata header: { u16 Ver=3, u16 Flags=0, u32 Qwords=2 }
    write16le(buf + 0, 3);
    write16le(buf + 2, 0);
    write32le(buf + 4, 2);
    // SCRA descriptors:
    //   R1: prologue len = 3 slots (Bundle 0)
    //   P7: pfs_when 0;  P3: pfs_gr 40
    //   P7: rp_when 1;   P3: rp_gr 41
    //   P7: mem_stack_f when=2 size=8 (128 bytes)
    //   R3: body len = 48 slots (Bundles 1..16)
    //   B2: epilogue ecount=0 t=6
    static const uint8_t descBytes[] = {
        0x03,             // R1: prologue size 3
        0xE6, 0x00,       // P7: pfs_when 0
        0xB1, 0x28,       // P3: pfs_gr 40
        0xE4, 0x01,       // P7: rp_when 1
        0xB0, 0xA9,       // P3: rp_gr 41
        0xE0, 0x02, 0x08, // P7: mem_stack_f t=2 size=8 (128B)
        0x61, 0x30,       // R3: body size 48
        0xC0, 0x06,       // B2: epilogue ecount=0 t=6
    };
    static_assert(sizeof(descBytes) == 16,
                  "IA-64 tail-merge unwind descriptors must be 2 qwords");
    memcpy(buf + 8, descBytes, sizeof(descBytes));
  }
};

class TailMergePDataChunkIA64 : public NonSectionChunk {
public:
  TailMergePDataChunkIA64(Chunk *tm, Chunk *unwind) : tm(tm), unwind(unwind) {
    setAlignment(4);
  }
  size_t getSize() const override { return 3 * sizeof(uint32_t); }
  MachineTypes getMachine() const override {
    return IMAGE_FILE_MACHINE_IA64;
  }

  void writeTo(uint8_t *buf) const override {
    write32le(buf + 0, tm->getRVA());
    write32le(buf + 4, tm->getRVA() + tm->getSize());
    write32le(buf + 8, unwind->getRVA());
  }

  Chunk *tm;
  Chunk *unwind;
};

// A chunk for the import descriptor table.
class DelayAddressChunk : public NonSectionChunk {
public:
  explicit DelayAddressChunk(COFFLinkerContext &ctx, Chunk *c)
      : thunk(c), ctx(ctx) {
    setAlignment(ctx.config.wordsize);
  }
  size_t getSize() const override { return ctx.config.wordsize; }

  void writeTo(uint8_t *buf) const override {
    uint64_t va = (thunk->getRVA() + ctx.config.imageBase) | getThumbBit();
    if (ctx.config.is64())
      write64le(buf, va);
    else
      write32le(buf, va);
  }

  void getBaserels(std::vector<Baserel> *res) override {
    res->emplace_back(rva, ctx.config.machine);
  }

  void getFixups(const COFFLinkerContext &,
                 std::vector<pdb::FixupRecord> &out) const override {
    uint16_t type;
    switch (ctx.config.machine) {
    case I386:
      type = IMAGE_REL_I386_DIR32;
      break;
    case ARMNT:
      type = IMAGE_REL_ARM_ADDR32;
      break;
    case AMD64:
      type = IMAGE_REL_AMD64_ADDR64;
      break;
    // Both hybrid views use ARM64 encodings for the IAT, even for x64 thunks.
    case ARM64:
    case ARM64EC:
    case ARM64X:
      type = IMAGE_REL_ARM64_ADDR64;
      break;
    default:
      llvm_unreachable("unsupported image machine");
    }
    out.emplace_back(type, pdb::FixupRecord::Function, rva,
                     thunk->getRVA() | getThumbBit());
  }

  Chunk *thunk;

private:
  uint32_t getThumbBit() const { return ctx.config.machine == ARMNT ? 1 : 0; }

  const COFFLinkerContext &ctx;
};

// Export table
// Read Microsoft PE/COFF spec 5.3 for details.

// A chunk for the export descriptor table.
class ExportDirectoryChunk : public NonSectionChunk {
public:
  ExportDirectoryChunk(int baseOrdinal, int maxOrdinal, int nameTabSize,
                       Chunk *d, Chunk *a, Chunk *n, Chunk *o,
                       uint32_t timeDateStamp)
      : baseOrdinal(baseOrdinal), maxOrdinal(maxOrdinal),
        nameTabSize(nameTabSize), dllName(d), addressTab(a), nameTab(n),
        ordinalTab(o), timeDateStamp(timeDateStamp) {}

  size_t getSize() const override {
    return sizeof(export_directory_table_entry);
  }

  void writeTo(uint8_t *buf) const override {
    memset(buf, 0, getSize());

    auto *e = (export_directory_table_entry *)(buf);
    e->TimeDateStamp = timeDateStamp;
    e->NameRVA = dllName->getRVA();
    e->OrdinalBase = baseOrdinal;
    e->AddressTableEntries = (maxOrdinal - baseOrdinal) + 1;
    e->NumberOfNamePointers = nameTabSize;
    e->ExportAddressTableRVA = addressTab->getRVA();
    e->NamePointerRVA = nameTab->getRVA();
    e->OrdinalTableRVA = ordinalTab->getRVA();
  }

  void getFixups(const COFFLinkerContext &ctx,
                 std::vector<pdb::FixupRecord> &out) const override {
    using Entry = export_directory_table_entry;
    addTableRVAFixup(ctx, out, rva + offsetof(Entry, NameRVA),
                     dllName->getRVA());
    addTableRVAFixup(ctx, out, rva + offsetof(Entry, ExportAddressTableRVA),
                     addressTab->getRVA());
    if (nameTabSize) {
      addTableRVAFixup(ctx, out, rva + offsetof(Entry, NamePointerRVA),
                       nameTab->getRVA());
      addTableRVAFixup(ctx, out, rva + offsetof(Entry, OrdinalTableRVA),
                       ordinalTab->getRVA());
    }
  }

  uint16_t baseOrdinal;
  uint16_t maxOrdinal;
  uint16_t nameTabSize;
  Chunk *dllName;
  Chunk *addressTab;
  Chunk *nameTab;
  Chunk *ordinalTab;
  uint32_t timeDateStamp;
};

class AddressTableChunk : public NonSectionChunk {
public:
  explicit AddressTableChunk(SymbolTable &symtab, size_t baseOrdinal,
                             size_t maxOrdinal)
      : baseOrdinal(baseOrdinal), size((maxOrdinal - baseOrdinal) + 1),
        symtab(symtab) {}
  size_t getSize() const override { return size * 4; }

  void writeTo(uint8_t *buf) const override {
    memset(buf, 0, getSize());

    for (const Export &e : symtab.exports) {
      assert(e.ordinal >= baseOrdinal && "Export symbol has invalid ordinal");
      // Subtract the OrdinalBase to get the index.
      uint8_t *p = buf + (e.ordinal - baseOrdinal) * 4;
      if (e.forwardChunk) {
        // The RVA of a forwarder's name string.
        write32le(p, e.forwardChunk->getRVA());
      } else {
        auto *sym = cast<Defined>(e.sym);
        assert(sym->getRVA() != 0 && "Exported symbol unmapped");
        // Exports of Thumb code have the LSB set. Like link.exe, this follows
        // the defining section rather than whether the export is DATA.
        write32le(p, symtab.machine == ARMNT ? getARMTargetRVA(sym)
                                             : sym->getRVA());
      }
    }
  }

  void getFixups(const COFFLinkerContext &ctx,
                 std::vector<pdb::FixupRecord> &out) const override {
    for (const Export &e : symtab.exports) {
      uint32_t site = rva + (e.ordinal - baseOrdinal) * sizeof(uint32_t);
      uint32_t target =
          (!e.forwardChunk && symtab.machine == ARMNT)
              ? getARMTargetRVA(cast<Defined>(e.sym))
              : getExportRVA(e);
      addTableRVAFixup(ctx, out, site, target, getExportFixupFlags(e));
    }
  }

private:
  static uint16_t getExportFixupFlags(const Export &e) {
    if (e.forwardChunk || e.data)
      return 0;
    auto *target = cast<Defined>(e.sym);
    if (auto *thunk = dyn_cast_or_null<ECExportThunkChunk>(target->getChunk()))
      target = thunk->target;
    if (auto *coff = dyn_cast<DefinedCOFF>(target))
      return coff->getCOFFSymbol().isFunctionDefinition()
                 ? pdb::FixupRecord::Function
                 : 0;
    return isa<DefinedImportThunk>(target) ? pdb::FixupRecord::Function : 0;
  }

  static uint32_t getExportRVA(const Export &e) {
    if (e.forwardChunk)
      return e.forwardChunk->getRVA();
    uint64_t target = cast<Defined>(e.sym)->getRVA();
    assert(target != 0 && "Exported symbol unmapped");
    return target;
  }

  size_t baseOrdinal;
  size_t size;
  const SymbolTable &symtab;
};

class NamePointersChunk : public NonSectionChunk {
public:
  explicit NamePointersChunk(std::vector<Chunk *> &v) : chunks(v) {}
  size_t getSize() const override { return chunks.size() * 4; }

  void writeTo(uint8_t *buf) const override {
    for (Chunk *c : chunks) {
      write32le(buf, c->getRVA());
      buf += 4;
    }
  }

  void getFixups(const COFFLinkerContext &ctx,
                 std::vector<pdb::FixupRecord> &out) const override {
    for (auto [i, chunk] : llvm::enumerate(chunks))
      addTableRVAFixup(ctx, out, rva + i * sizeof(uint32_t), chunk->getRVA());
  }

private:
  std::vector<Chunk *> chunks;
};

class ExportOrdinalChunk : public NonSectionChunk {
public:
  explicit ExportOrdinalChunk(const SymbolTable &symtab, size_t baseOrdinal,
                              size_t tableSize)
      : baseOrdinal(baseOrdinal), size(tableSize), symtab(symtab) {}
  size_t getSize() const override { return size * 2; }

  void writeTo(uint8_t *buf) const override {
    for (const Export &e : symtab.exports) {
      if (e.noname)
        continue;
      assert(e.ordinal >= baseOrdinal && "Export symbol has invalid ordinal");
      // This table stores unbiased indices, so subtract OrdinalBase.
      write16le(buf, e.ordinal - baseOrdinal);
      buf += 2;
    }
  }

private:
  size_t baseOrdinal;
  size_t size;
  const SymbolTable &symtab;
};

} // anonymous namespace

DenseMap<ImportFile *, size_t> getImportLoadOrder(COFFLinkerContext &ctx) {
  DenseMap<ImportFile *, size_t> loadIndex;
  for (ImportFile *f : ctx.importFileInstances)
    loadIndex.try_emplace(f, loadIndex.size());
  return loadIndex;
}

DenseMap<Symbol *, size_t> getFirstReferenceOrder(COFFLinkerContext &ctx) {
  DenseMap<Symbol *, size_t> refIndex;
  for (ObjFile *file : ctx.objFileInstances)
    for (Symbol *sym : file->getSymbols())
      if (sym)
        refIndex.try_emplace(sym, refIndex.size());
  return refIndex;
}

size_t getFirstReference(const DenseMap<Symbol *, size_t> &refIndex,
                         ImportFile *file) {
  size_t r = SIZE_MAX;
  for (Symbol *s : {static_cast<Symbol *>(file->impSym),
                    static_cast<Symbol *>(file->thunkSym)}) {
    auto it = s ? refIndex.find(s) : refIndex.end();
    if (it != refIndex.end())
      r = std::min(r, it->second);
  }
  return r;
}

// Lay out the import tables as link.exe does:
//  - the import address and lookup tables group the imports by DLL, in order
//    of DLL name, and list each DLL's imports in the order the input first
//    references them, except that with fewer than 8 imports from a DLL the
//    first one is listed last;
//  - the import directory and the names follow the order of the import
//    libraries, each DLL's hint/name entries (in reference order) followed by
//    its name.
void IdataContents::createLikeLinkExe(COFFLinkerContext &ctx) {
  struct Group {
    StringRef dllName;
    std::vector<DefinedImportData *> syms;
    size_t first;
    size_t archive;
    Chunk *lookupTab = nullptr;
    Chunk *addressTab = nullptr;
  };
  std::vector<DefinedImportData *> ordered = imports;
  ordered.insert(ordered.end(), deadImports.begin(), deadImports.end());
  DenseSet<DefinedImportData *> dead(deadImports.begin(), deadImports.end());
  sortImportsByFirstReference(ctx, ordered, [](DefinedImportData *sym) {
    return sym->file;
  });

  std::vector<Group> groups;
  StringMap<size_t> index;
  for (DefinedImportData *sym : ordered) {
    auto [it, inserted] =
        index.try_emplace(sym->getDLLName().lower(), groups.size());
    if (inserted) {
      Group g;
      g.dllName = sym->getDLLName();
      g.first = groups.size();
      g.archive = ctx.archiveOrder.lookup(sym->file->parentName);
      groups.push_back(g);
    }
    groups[it->second].syms.push_back(sym);
  }

  std::vector<Group *> byName, byArchive;
  for (Group &g : groups) {
    byName.push_back(&g);
    byArchive.push_back(&g);
  }
  llvm::stable_sort(byName, [](const Group *a, const Group *b) {
    return a->dllName < b->dllName;
  });
  llvm::stable_sort(byArchive, [](const Group *a, const Group *b) {
    return std::make_pair(a->archive, a->first) <
           std::make_pair(b->archive, b->first);
  });

  DenseMap<DefinedImportData *, HintNameChunk *> hintOf;
  for (Group *g : byName) {
    std::vector<DefinedImportData *> syms = g->syms;
    if (syms.size() < 8)
      std::rotate(syms.begin(), syms.begin() + 1, syms.end());
    llvm::erase_if(syms, [&](DefinedImportData *s) { return dead.contains(s); });
    if (syms.empty())
      continue;
    size_t base = lookups.size();
    for (DefinedImportData *s : syms) {
      uint16_t ord = s->getOrdinal();
      if (s->getExternalName().empty()) {
        lookups.push_back(make<OrdinalOnlyChunk>(ctx, ord));
        addresses.push_back(make<OrdinalOnlyChunk>(ctx, ord));
      } else {
        auto *hint = make<HintNameChunk>(s->getExternalName(), ord);
        hint->setAlignment(2);
        hintOf[s] = hint;
        lookups.push_back(make<LookupChunk>(ctx, hint));
        addresses.push_back(make<LookupChunk>(ctx, hint));
      }
      s->setLocation(addresses.back());
    }
    g->lookupTab = lookups[base];
    g->addressTab = addresses[base];
    lookups.push_back(make<NullChunk>(ctx));
    addresses.push_back(make<NullChunk>(ctx));
  }

  for (Group *g : byArchive) {
    if (!g->lookupTab)
      continue;
    for (DefinedImportData *s : g->syms)
      if (HintNameChunk *hint = hintOf.lookup(s))
        hints.push_back(hint);
    // link.exe pads each DLL name to an even size.
    StringRef dllName = g->dllName;
    if (dllName.size() % 2 == 0)
      dllName = saver().save(StringRef(std::string(dllName) + '\0'));
    auto *name = make<StringChunk>(dllName);
    name->setAlignment(2);
    hints.push_back(name);
    auto *dir = make<ImportDirectoryChunk>(name);
    dir->lookupTab = g->lookupTab;
    dir->addressTab = g->addressTab;
    dirs.push_back(dir);
  }
  dirs.push_back(make<NullChunk>(sizeof(ImportDirectoryTableEntry), 4));
}

void IdataContents::create(COFFLinkerContext &ctx) {
  if (ctx.config.linkExeLayout() && !ctx.hybridSymtab) {
    createLikeLinkExe(ctx);
    return;
  }
  std::vector<std::vector<DefinedImportData *>> v = binImports(ctx, imports);

  // In hybrid images, EC and native code are usually very similar,
  // resulting in a highly similar set of imported symbols. Consequently,
  // their import tables can be shared, with ARM64X relocations handling any
  // differences. Identify matching import files used by EC and native code, and
  // merge them into a single hybrid import entry.
  if (ctx.hybridSymtab) {
    for (std::vector<DefinedImportData *> &syms : v) {
      std::vector<DefinedImportData *> hybridSyms;
      ImportFile *prev = nullptr;
      for (DefinedImportData *sym : syms) {
        ImportFile *file = sym->file;
        // At this stage, symbols are sorted by base name, ensuring that
        // compatible import files, if present, are adjacent. Check if the
        // current symbol's file imports the same symbol as the previously added
        // one (if any and if it was not already merged). Additionally, verify
        // that one of them is native while the other is EC. In rare cases,
        // separate matching import entries may exist within the same namespace,
        // which cannot be merged.
        if (!prev || file->isEC() == prev->isEC() ||
            !file->isSameImport(prev)) {
          // We can't merge the import file, just add it to hybridSyms
          // and set prev to its file so that we can try to match the next
          // symbol.
          hybridSyms.push_back(sym);
          prev = file;
          continue;
        }

        // A matching symbol may appear in syms in any order. The native variant
        // exposes a subset of EC symbols and chunks, so always use the EC
        // variant as the hybrid import file. If the native file was already
        // added, replace it with the EC symbol in hybridSyms. Otherwise, the EC
        // variant is already pushed, so we can simply merge it.
        if (file->isEC()) {
          hybridSyms.pop_back();
          hybridSyms.push_back(sym);
        }

        // Merge import files by storing their hybrid form in the corresponding
        // file class.
        prev->hybridFile = file;
        file->hybridFile = prev;
        prev = nullptr; // A hybrid import file cannot be merged again.
      }

      // Sort symbols by type: native-only files first, followed by merged
      // hybrid files, and then EC-only files.
      llvm::stable_sort(hybridSyms,
                        [](DefinedImportData *a, DefinedImportData *b) {
                          if (a->file->hybridFile)
                            return !b->file->hybridFile && b->file->isEC();
                          return !a->file->isEC() && b->file->isEC();
                        });
      syms = std::move(hybridSyms);
    }
  }

  // Create .idata contents for each DLL.
  for (std::vector<DefinedImportData *> &syms : v) {
    // Create lookup and address tables. If they have external names,
    // we need to create hintName chunks to store the names.
    // If they don't (if they are import-by-ordinals), we store only
    // ordinal values to the table.
    size_t base = lookups.size();
    Chunk *lookupsTerminator = nullptr, *addressesTerminator = nullptr;
    uint32_t nativeOnly = 0;
    for (DefinedImportData *s : syms) {
      uint16_t ord = s->getOrdinal();
      HintNameChunk *hintChunk = nullptr;
      Chunk *lookupsChunk, *addressesChunk;

      if (s->getExternalName().empty()) {
        lookupsChunk = make<OrdinalOnlyChunk>(ctx, ord);
        addressesChunk = make<OrdinalOnlyChunk>(ctx, ord);
      } else {
        hintChunk = make<HintNameChunk>(s->getExternalName(), ord);
        lookupsChunk = make<LookupChunk>(ctx, hintChunk);
        addressesChunk = make<LookupChunk>(ctx, hintChunk);
        hints.push_back(hintChunk);
      }

      // Detect the first EC-only import in the hybrid IAT. Emit null chunk
      // as a terminator for the native view, and add an ARM64X relocation to
      // replace it with the correct import for the EC view.
      //
      // Additionally, for MSVC compatibility, store the lookup and address
      // chunks and append them at the end of EC-only imports, where a null
      // terminator chunk would typically be placed. Since they appear after
      // the native terminator, they will be ignored in the native view.
      // In the EC view, they should act as terminators, so emit ZEROFILL
      // relocations overriding them.
      if (ctx.config.machine == ARM64X && !lookupsTerminator &&
          s->file->isEC() && !s->file->hybridFile) {
        lookupsTerminator = lookupsChunk;
        addressesTerminator = addressesChunk;
        lookupsChunk = make<NullChunk>(ctx);
        addressesChunk = make<NullChunk>(ctx);

        Arm64XRelocVal relocVal = hintChunk;
        if (!hintChunk)
          relocVal = (1ULL << 63) | ord;
        ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE,
                               sizeof(uint64_t), lookupsChunk, relocVal);
        ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_VALUE,
                               sizeof(uint64_t), addressesChunk, relocVal);
        ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_ZEROFILL,
                               sizeof(uint64_t), lookupsTerminator);
        ctx.dynamicRelocs->add(IMAGE_DVRT_ARM64X_FIXUP_TYPE_ZEROFILL,
                               sizeof(uint64_t), addressesTerminator);
      }

      lookups.push_back(lookupsChunk);
      addresses.push_back(addressesChunk);

      if (s->file->isEC()) {
        auto chunk = make<AuxImportChunk>(s->file);
        auxIat.push_back(chunk);
        s->file->impECSym->setLocation(chunk);

        chunk = make<AuxImportChunk>(s->file);
        auxIatCopy.push_back(chunk);
        s->file->auxImpCopySym->setLocation(chunk);
      } else if (ctx.hybridSymtab) {
        // Fill the auxiliary IAT with null chunks for native-only imports.
        auxIat.push_back(make<NullChunk>(ctx));
        auxIatCopy.push_back(make<NullChunk>(ctx));
        ++nativeOnly;
      }
    }
    // Terminate with null values.
    lookups.push_back(lookupsTerminator ? lookupsTerminator
                                        : make<NullChunk>(ctx));
    addresses.push_back(addressesTerminator ? addressesTerminator
                                            : make<NullChunk>(ctx));
    if (ctx.symtab.isEC()) {
      auxIat.push_back(make<NullChunk>(ctx));
      auxIatCopy.push_back(make<NullChunk>(ctx));
    }

    for (int i = 0, e = syms.size(); i < e; ++i) {
      syms[i]->setLocation(addresses[base + i]);
      if (syms[i]->file->hybridFile)
        syms[i]->file->hybridFile->impSym->setLocation(addresses[base + i]);
    }

    // Create the import table header.
    dllNames.push_back(make<StringChunk>(syms[0]->getDLLName()));
    auto *dir = make<ImportDirectoryChunk>(dllNames.back());

    if (ctx.hybridSymtab && nativeOnly) {
      if (ctx.config.machine != ARM64X)
        // On pure ARM64EC targets, skip native-only imports in the import
        // directory.
        base += nativeOnly;
      else if (nativeOnly) {
        // If native-only imports exist, they will appear as a prefix to all
        // imports. Emit ARM64X relocations to skip them in the EC view.
        ctx.dynamicRelocs->add(
            IMAGE_DVRT_ARM64X_FIXUP_TYPE_DELTA, 0,
            Arm64XRelocVal(
                dir, offsetof(ImportDirectoryTableEntry, ImportLookupTableRVA)),
            nativeOnly * sizeof(uint64_t));
        ctx.dynamicRelocs->add(
            IMAGE_DVRT_ARM64X_FIXUP_TYPE_DELTA, 0,
            Arm64XRelocVal(dir, offsetof(ImportDirectoryTableEntry,
                                         ImportAddressTableRVA)),
            nativeOnly * sizeof(uint64_t));
      }
    }

    dir->lookupTab = lookups[base];
    dir->addressTab = addresses[base];
    dirs.push_back(dir);
  }
  // Add null terminator.
  dirs.push_back(make<NullChunk>(sizeof(ImportDirectoryTableEntry), 4));
}

std::vector<Chunk *> DelayLoadContents::getChunks() {
  std::vector<Chunk *> v;
  v.insert(v.end(), dirs.begin(), dirs.end());
  v.insert(v.end(), names.begin(), names.end());
  v.insert(v.end(), hintNames.begin(), hintNames.end());
  v.insert(v.end(), boundTabs.begin(), boundTabs.end());
  v.insert(v.end(), unloadTabs.begin(), unloadTabs.end());
  v.insert(v.end(), plabels.begin(), plabels.end());
  v.insert(v.end(), dllNames.begin(), dllNames.end());
  return v;
}

std::vector<Chunk *> DelayLoadContents::getDataChunks() {
  std::vector<Chunk *> v;
  v.insert(v.end(), moduleHandles.begin(), moduleHandles.end());
  v.insert(v.end(), addresses.begin(), addresses.end());
  return v;
}

uint64_t DelayLoadContents::getDirSize() {
  return dirs.size() * sizeof(delay_import_directory_table_entry);
}

void DelayLoadContents::create() {
  std::vector<std::vector<DefinedImportData *>> v = binImports(ctx, imports);

  // Like link.exe, list each DLL's hint/name entries in the order the imports
  // were first referenced, and their table entries in that order too except
  // that the first and last entries are swapped in short lists, and the
  // second to last entry is moved second in longer ones.
  bool linkExe = ctx.config.linkExeDelayLoadLayout();

  // Create .didat contents for each DLL.
  for (std::vector<DefinedImportData *> &syms : v) {
    std::vector<DefinedImportData *> hintOrder;
    DenseMap<DefinedImportData *, Chunk *> hintOf;
    // (For ARM64EC, link.exe's order is closer to lld's sorted one.)
    if (ctx.config.linkExeLayout()) {
      sortImportsByFirstReference(ctx, syms, [](DefinedImportData *sym) {
        return sym->file;
      });
      hintOrder = syms;
      size_t n = syms.size();
      if (n < 8)
        std::swap(syms[0], syms[n - 1]);
      else
        std::rotate(syms.begin() + 1, syms.begin() + n - 2,
                    syms.begin() + n - 1);
    }

    // Create the delay import table header.
    dllNames.push_back(make<StringChunk>(syms[0]->getDLLName()));
    auto *dir = make<DelayDirectoryChunk>(dllNames.back());

    size_t base = addresses.size();
    size_t unloadBase = unloadTabs.size();
    ctx.forEachSymtab([&](SymbolTable &symtab) {
      if (symtab.isEC()) {
        if (ctx.config.machine == ARM64X) {
          // For hybrid images, emit null-terminated native import entries
          // followed by null-terminated EC entries. If a view is missing
          // imports for a given module, only terminators are emitted. Emit
          // ARM64X relocations to skip native entries in the EC view.
          ctx.dynamicRelocs->add(
              IMAGE_DVRT_ARM64X_FIXUP_TYPE_DELTA, 0,
              Arm64XRelocVal(dir, offsetof(delay_import_directory_table_entry,
                                           DelayImportAddressTable)),
              (addresses.size() - base) * sizeof(uint64_t));
          ctx.dynamicRelocs->add(
              IMAGE_DVRT_ARM64X_FIXUP_TYPE_DELTA, 0,
              Arm64XRelocVal(dir, offsetof(delay_import_directory_table_entry,
                                           DelayImportNameTable)),
              (addresses.size() - base) * sizeof(uint64_t));
          if (ctx.config.delayUnload) {
            ctx.dynamicRelocs->add(
                IMAGE_DVRT_ARM64X_FIXUP_TYPE_DELTA, 0,
                Arm64XRelocVal(dir, offsetof(delay_import_directory_table_entry,
                                             UnloadDelayImportTable)),
                (unloadTabs.size() - unloadBase) * sizeof(uint64_t));
          }
          if (linkExe && !ctx.config.delayNoBind) {
            ctx.dynamicRelocs->add(
                IMAGE_DVRT_ARM64X_FIXUP_TYPE_DELTA, 0,
                Arm64XRelocVal(dir, offsetof(delay_import_directory_table_entry,
                                             BoundDelayImportTable)),
                (addresses.size() - base) * sizeof(uint64_t));
          }
        } else {
          base = addresses.size();
          unloadBase = unloadTabs.size();
        }
      }

      Chunk *tm = nullptr;
      size_t firstThunk = thunks.size();

      for (DefinedImportData *s : syms) {
        // Process only the symbols belonging to the current symtab.
        if (symtab.isEC() != s->file->isEC())
          continue;

        if (!tm) {
          tm = newTailMergeChunk(symtab, dir);
          Chunk *pdataChunk = newTailMergePDataChunk(symtab, tm);
          if (pdataChunk)
            pdata.push_back(pdataChunk);
        }

        Chunk *t = newThunkChunk(s, tm);
        Chunk *target = t;
        if (ctx.config.machine == IMAGE_FILE_MACHINE_IA64) {
          target = make<DelayPlabelChunkIA64>(ctx, t);
          plabels.push_back(target);
        }
        auto *a = make<DelayAddressChunk>(ctx, target);
        addresses.push_back(a);
        if (ctx.config.delayUnload)
          unloadTabs.push_back(make<DelayAddressChunk>(ctx, target));
        s->setLocation(a);
        thunks.push_back(t);
        StringRef extName = s->getExternalName();
        if (extName.empty()) {
          names.push_back(make<OrdinalOnlyChunk>(ctx, s->getOrdinal()));
        } else {
          auto *c = make<HintNameChunk>(extName,
                                        linkExe ? s->getOrdinal() : 0);
          names.push_back(make<LookupChunk>(ctx, c));
          if (linkExe)
            hintOf[s] = c;
          else
            hintNames.push_back(c);
        }
        // Add a synthetic symbol for this load thunk, using the
        // "__imp___load" prefix, in case this thunk needs to be added to the
        // list of valid call targets for Control Flow Guard (including for
        // ordinal-only NONAME imports).
        StringRef thunkName = extName;
        if (thunkName.empty()) {
          thunkName = s->getName();
          thunkName.consume_front("__imp_");
        }
        StringRef symName = saver().save("__imp___load_" + thunkName);
        s->loadThunkSym =
            cast<DefinedSynthetic>(symtab.addSynthetic(symName, t));

        if (symtab.isEC()) {
          auto chunk = make<AuxImportChunk>(s->file);
          auxIat.push_back(chunk);
          s->file->impECSym->setLocation(chunk);

          chunk = make<AuxImportChunk>(s->file);
          auxIatCopy.push_back(chunk);
          s->file->auxImpCopySym->setLocation(chunk);
        } else if (ctx.config.machine == ARM64X) {
          // Fill the auxiliary IAT with null chunks for native imports.
          auxIat.push_back(make<NullChunk>(ctx));
          auxIatCopy.push_back(make<NullChunk>(ctx));
        }
      }

      if (tm) {
        // link.exe puts the tail-merge code before the thunks.
        if (linkExe)
          thunks.insert(thunks.begin() + firstThunk, tm);
        else
          thunks.push_back(tm);
        StringRef tmName =
            saver().save("__tailMerge_" + syms[0]->getDLLName().lower());
        symtab.addSynthetic(tmName, tm);
      }

      // Skip terminators on pure ARM64EC target if there are no native imports.
      if (!tm && !symtab.isEC() && ctx.config.machine != ARM64X)
        return;

      // Terminate with null values.
      // link.exe uses pointer-sized terminators (and module handles).
      size_t nullSize = linkExe ? ctx.config.wordsize : 8;
      addresses.push_back(make<NullChunk>(ctx, nullSize));
      names.push_back(make<NullChunk>(ctx, nullSize));
      if (ctx.config.delayUnload)
        unloadTabs.push_back(make<NullChunk>(ctx, nullSize));
      if (ctx.symtab.isEC()) {
        auxIat.push_back(make<NullChunk>(ctx, 8));
        auxIatCopy.push_back(make<NullChunk>(ctx, 8));
      }
    });

    size_t mhSize = linkExe ? ctx.config.wordsize : 8;
    auto *mh = make<NullChunk>(mhSize, mhSize);
    moduleHandles.push_back(mh);

    // Fill the delay import table header fields.
    dir->moduleHandle = mh;
    dir->addressTab = addresses[base];
    dir->nameTab = names[base];
    if (ctx.config.delayUnload)
      dir->unloadTab = unloadTabs[unloadBase];
    dirs.push_back(dir);

    if (linkExe) {
      if (hintOrder.empty())
        hintOrder = syms;
      for (DefinedImportData *s : hintOrder)
        if (Chunk *c = hintOf.lookup(s))
          hintNames.push_back(c);
      // link.exe also emits an (unbound, all-zero) bound import address
      // table the size of the import address table, unless /delay:nobind is
      // specified.
      if (!ctx.config.delayNoBind) {
        dir->boundTab = make<NullChunk>((addresses.size() - base) *
                                            ctx.config.wordsize,
                                        ctx.config.wordsize);
        boundTabs.push_back(dir->boundTab);
      }
    }
  }

  ctx.forEachSymtab([&](SymbolTable &symtab) {
    if (symtab.tailMergeUnwindInfoChunk)
      unwindinfo.push_back(symtab.tailMergeUnwindInfoChunk);
  });
  // Add null terminator.
  dirs.push_back(
      make<NullChunk>(sizeof(delay_import_directory_table_entry), 4));
}

Chunk *DelayLoadContents::newTailMergeChunk(SymbolTable &symtab, Chunk *dir) {
  auto helper = cast_or_null<Defined>(symtab.delayLoadHelper);
  switch (symtab.machine) {
  case AMD64:
  case ARM64EC:
    return make<TailMergeChunkX64>(dir, helper);
  case I386:
    return make<TailMergeChunkX86>(ctx, dir, helper);
  case ARMNT:
    return make<TailMergeChunkARM>(ctx, dir, helper,
                                   ctx.config.linkExeLayout());
  case ARM64:
    return make<TailMergeChunkARM64>(
        dir, helper, ctx.config.linkExeLayout() && !ctx.hybridSymtab);
  case RISCV64:
    return make<TailMergeChunkRISCV64>(dir, helper);
  case IMAGE_FILE_MACHINE_POWERPC:
    return make<TailMergeChunkPPC>(ctx, dir, helper);
  case IMAGE_FILE_MACHINE_ALPHA:
  case IMAGE_FILE_MACHINE_ALPHA64:
    return make<TailMergeChunkAlpha>(ctx, dir, helper, symtab.machine);
  case IMAGE_FILE_MACHINE_R4000:
    return make<TailMergeChunkMIPS>(ctx, dir, helper);
  case IMAGE_FILE_MACHINE_IA64:
    return make<TailMergeChunkIA64>(ctx, dir, helper);
  default:
    fatal("delay loading is not supported for this machine type");
  }
}

Chunk *DelayLoadContents::newTailMergePDataChunk(SymbolTable &symtab,
                                                 Chunk *tm) {
  switch (symtab.machine) {
  case AMD64:
  case ARM64EC:
    if (!symtab.tailMergeUnwindInfoChunk)
      symtab.tailMergeUnwindInfoChunk = make<TailMergeUnwindInfoX64>();
    return make<TailMergePDataChunkX64>(tm, symtab.tailMergeUnwindInfoChunk);
  case ARM64:
    // The short form written for link.exe-compatible layouts is described by
    // link.exe's packed unwind data; the long form needs an .xdata record.
    if (cast<TailMergeChunkARM64>(tm)->shortCall)
      return make<TailMergePackedPDataChunkARM64>(tm);
    if (!symtab.tailMergeUnwindInfoChunk)
      symtab.tailMergeUnwindInfoChunk = make<TailMergeUnwindInfoARM64>();
    return make<TailMergePDataChunkARM64>(tm, symtab.tailMergeUnwindInfoChunk);
  case ARMNT: {
    // Like link.exe, describe how to unwind through the tail-merge code. Give
    // each tail-merge chunk its own unwind record so FunctionLength updates if
    // it dynamically extends from BL to MOVW/MOVT+BLX.
    if (!cast<TailMergeChunkARM>(tm)->shortCall)
      return nullptr;
    Chunk *unwind = make<TailMergeUnwindInfoARM>(tm);
    unwindinfo.push_back(unwind);
    return make<TailMergePDataChunkARM>(tm, unwind);
  }
  case RISCV64:
    if (!symtab.tailMergeUnwindInfoChunk)
      symtab.tailMergeUnwindInfoChunk = make<TailMergeUnwindInfoRISCV64>();
    return make<TailMergePDataChunkRISCV64>(tm,
                                            symtab.tailMergeUnwindInfoChunk);
  case IMAGE_FILE_MACHINE_POWERPC:
    if (ctx.ntuwImage) {
      if (!symtab.tailMergeUnwindInfoChunk)
        symtab.tailMergeUnwindInfoChunk = make<TailMergeUnwindInfoPPCNTUW>();
      return make<TailMergePDataChunkPPCNTUW>(tm,
                                              symtab.tailMergeUnwindInfoChunk);
    }
    return make<TailMergePDataChunkPPC>(ctx, tm);
  case IMAGE_FILE_MACHINE_ALPHA:
  case IMAGE_FILE_MACHINE_ALPHA64:
    if (ctx.ntuwImage) {
      if (!symtab.tailMergeUnwindInfoChunk)
        symtab.tailMergeUnwindInfoChunk =
            make<TailMergeUnwindInfoAlphaNTUW>(symtab.machine);
      return make<TailMergePDataChunkAlphaNTUW>(
          tm, symtab.tailMergeUnwindInfoChunk, symtab.machine);
    }
    return make<TailMergePDataChunkAlpha>(ctx, tm, symtab.machine);
  case IMAGE_FILE_MACHINE_R4000:
    if (ctx.ntuwImage) {
      if (!symtab.tailMergeUnwindInfoChunk)
        symtab.tailMergeUnwindInfoChunk = make<TailMergeUnwindInfoMIPSNTUW>();
      return make<TailMergePDataChunkMIPSNTUW>(tm,
                                               symtab.tailMergeUnwindInfoChunk);
    }
    return make<TailMergePDataChunkMIPS>(ctx, tm);
  case IMAGE_FILE_MACHINE_IA64:
    if (!symtab.tailMergeUnwindInfoChunk)
      symtab.tailMergeUnwindInfoChunk = make<TailMergeUnwindInfoIA64>();
    return make<TailMergePDataChunkIA64>(tm, symtab.tailMergeUnwindInfoChunk);
  default:
    return nullptr; // Just don't generate unwind info.
  }
}

Chunk *DelayLoadContents::newThunkChunk(DefinedImportData *s,
                                        Chunk *tailMerge) {
  switch (s->file->getMachineType()) {
  case AMD64:
  case ARM64EC:
    return make<ThunkChunkX64>(s, tailMerge);
  case I386:
    return make<ThunkChunkX86>(ctx, s, tailMerge);
  case ARMNT:
    return make<ThunkChunkARM>(ctx, s, tailMerge);
  case ARM64:
    return make<ThunkChunkARM64>(s, tailMerge);
  case RISCV64:
    return make<ThunkChunkRISCV64>(s, tailMerge);
  case IMAGE_FILE_MACHINE_POWERPC:
    return make<ThunkChunkPPC>(ctx, s, tailMerge);
  case IMAGE_FILE_MACHINE_ALPHA:
  case IMAGE_FILE_MACHINE_ALPHA64:
    return make<ThunkChunkAlpha>(ctx, s, tailMerge, s->file->getMachineType());
  case IMAGE_FILE_MACHINE_R4000:
    return make<ThunkChunkMIPS>(ctx, s, tailMerge);
  case IMAGE_FILE_MACHINE_IA64:
    return make<ThunkChunkIA64>(ctx, s, tailMerge);
  default:
    fatal("delay loading is not supported for this machine type");
  }
}

void createEdataChunks(SymbolTable &symtab, std::vector<Chunk *> &chunks) {
  unsigned baseOrdinal = 1 << 16, maxOrdinal = 0;
  for (Export &e : symtab.exports) {
    baseOrdinal = std::min(baseOrdinal, (unsigned)e.ordinal);
    maxOrdinal = std::max(maxOrdinal, (unsigned)e.ordinal);
  }
  // Ordinals must start at 1 as suggested in:
  // https://learn.microsoft.com/en-us/cpp/build/reference/export-exports-a-function?view=msvc-170
  assert(baseOrdinal >= 1);

  // link.exe names the module as the .def file's LIBRARY statement does, if
  // there is one (appending .dll/.exe when no extension is given).
  Configuration &config = symtab.ctx.config;
  bool linkExe = config.linkExeLayout();
  auto *dllName = make<StringChunk>(
      linkExe && !config.importName.empty()
          ? saver().save(symtab.ctx.driver.getImportName(/*asLib=*/false))
          : sys::path::filename(config.outputFile));
  auto *addressTab = make<AddressTableChunk>(symtab, baseOrdinal, maxOrdinal);
  std::vector<Chunk *> names;
  for (Export &e : symtab.exports)
    if (!e.noname)
      names.push_back(make<StringChunk>(e.exportName));

  std::vector<Chunk *> forwards;
  for (Export &e : symtab.exports) {
    if (e.forwardTo.empty())
      continue;
    e.forwardChunk = make<StringChunk>(e.forwardTo);
    forwards.push_back(e.forwardChunk);
  }

  auto *nameTab = make<NamePointersChunk>(names);
  auto *ordinalTab =
      make<ExportOrdinalChunk>(symtab, baseOrdinal, names.size());
  // link.exe writes -1 as the export table's time stamp.
  auto *dir = make<ExportDirectoryChunk>(baseOrdinal, maxOrdinal, names.size(),
                                         dllName, addressTab, nameTab,
                                         ordinalTab, linkExe ? 0xffffffff : 0);
  chunks.push_back(dir);
  if (!linkExe)
    chunks.push_back(dllName);
  chunks.push_back(addressTab);
  chunks.push_back(nameTab);
  chunks.push_back(ordinalTab);
  // link.exe puts the module name after the tables.
  if (linkExe)
    chunks.push_back(dllName);
  chunks.insert(chunks.end(), names.begin(), names.end());
  chunks.insert(chunks.end(), forwards.begin(), forwards.end());
}

} // namespace lld::coff
