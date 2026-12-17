//===- Target.h -------------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLD_COFF_TARGET_H
#define LLD_COFF_TARGET_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/Object/COFF.h"
#include <cstdint>
#include <memory>
#include <optional>

namespace lld::coff {

class Chunk;
class COFFLinkerContext;
class Defined;
class OutputSection;
class SectionChunk;

struct BaserelInfo {
  uint32_t offset;
  uint8_t type;
  uint16_t extra = 0;
  uint16_t extra2 = 0;
};

class TargetInfo {
public:
  explicit TargetInfo(COFFLinkerContext &ctx) : ctx(ctx) {}
  virtual ~TargetInfo() = default;

  virtual void applyRelocation(const SectionChunk &section, uint8_t *off,
                               const llvm::object::coff_relocation &rel,
                               OutputSection *os, uint64_t s, uint64_t p) const;

  // Metadata records do not refer to an ordinary symbol table entry.
  virtual bool
  isMetadataRelocation(const llvm::object::coff_relocation &rel) const {
    return false;
  }

  // Addend/hint metadata records store an immediate value rather than a symbol
  // table index in SymbolTableIndex (e.g., PAIR, ALPHA_LITUSE).
  virtual bool
  isAddendRelocation(const llvm::object::coff_relocation &rel) const {
    return false;
  }

  // Find the PAIR record associated with rel and decode its addend.
  virtual int64_t getPairAddend(const SectionChunk &section,
                                const llvm::object::coff_relocation &rel) const;

  virtual std::optional<BaserelInfo>
  getBaserel(const SectionChunk &section,
             const llvm::object::coff_relocation &rel, uint64_t targetRVA,
             std::optional<uint16_t> relocationValue) const = 0;

  virtual void appendBaserels(const SectionChunk &section,
                              const llvm::object::coff_relocation &rel,
                              uint64_t targetRVA,
                              std::optional<uint16_t> relocationValue,
                              llvm::SmallVectorImpl<BaserelInfo> &out) const {
    if (std::optional<BaserelInfo> br =
            getBaserel(section, rel, targetRVA, relocationValue))
      out.push_back(*br);
  }

protected:
  COFFLinkerContext &ctx;
};

std::unique_ptr<TargetInfo> createTargetInfo(COFFLinkerContext &ctx,
                                             llvm::COFF::MachineTypes machine);

void applyMOV32T(uint8_t *off, uint32_t v);
void applyBranch24T(uint8_t *off, int64_t v);
int32_t getARMBranchAddend(uint16_t type, const uint8_t *loc);
bool isARMThumbChunk(const Chunk *c);
bool isARMThumbTarget(Defined *sym);
uint64_t getARMTargetRVA(Defined *sym);

void applyArm64Addr(uint8_t *off, uint64_t s, uint64_t p, int shift);
void applyArm64Imm(uint8_t *off, uint64_t imm, uint32_t rangeLimit);
void applyArm64Ldr(uint8_t *off, uint64_t imm);
void applyArm64Branch26(uint8_t *off, int64_t v);

void writePPC32(uint8_t *off, uint32_t v, bool isLE);
void applyPPCImm16(uint8_t *off, uint16_t v, bool isLE);

// IA-64 (Itanium) 128-bit bundle pack/unpack and 41-bit slot patching helpers.
constexpr uint64_t IA64SlotMask = (1ULL << 41) - 1;
constexpr uint64_t IA64NopM = 0x00008000000ULL;
constexpr uint64_t IA64NopI = 0x00008000000ULL;
constexpr uint64_t IA64NopF = 0x00008000000ULL;
constexpr uint64_t IA64NopX = 0x00008000000ULL;
constexpr uint64_t IA64NopB = 0x04000000000ULL;

void packIA64Bundle(uint8_t *buf, uint8_t tmpl, uint64_t s0, uint64_t s1,
                    uint64_t s2);
void unpackIA64Bundle(const uint8_t *buf, uint8_t &tmpl, uint64_t &s0,
                      uint64_t &s1, uint64_t &s2);
uint64_t patchIA64Imm14(uint64_t slot, uint64_t v);
uint64_t patchIA64Imm22(uint64_t slot, uint64_t v);
void patchIA64Imm64(uint64_t &s1, uint64_t &s2, uint64_t v);
uint64_t patchIA64PCRel21B(uint64_t slot, uint64_t d21);
uint64_t patchIA64PCRel21M(uint64_t slot, uint64_t d21);
uint64_t patchIA64PCRel21F(uint64_t slot, uint64_t d21);
void patchIA64PCRel60(uint64_t &s1, uint64_t &s2, uint64_t d60);
int64_t readIA64Imm14(uint64_t slot);
int64_t readIA64Imm22(uint64_t slot);
uint64_t readIA64Imm64(uint64_t s1, uint64_t s2);
int64_t readIA64PCRel21B(uint64_t slot);
int64_t readIA64PCRel21M(uint64_t slot);
int64_t readIA64PCRel21F(uint64_t slot);
int64_t readIA64PCRel60(uint64_t s1, uint64_t s2);
int64_t getIA64TrailingAddend(llvm::ArrayRef<llvm::object::coff_relocation> relocs,
                              const llvm::object::coff_relocation &rel);
int64_t getIA64TrailingAddend(const SectionChunk &sec,
                              const llvm::object::coff_relocation &rel);

// RISC-V 64-bit instruction immediate patching and decoding helpers.
void applyRISCVUImm20(uint8_t *off, int64_t v);
void applyRISCVIImm12(uint8_t *off, int64_t v);
void applyRISCVSImm12(uint8_t *off, int64_t v);
void applyRISCVPCRel32I(uint8_t *off, int64_t delta);
int64_t readRISCVJalImm(const uint8_t *off);

} // namespace lld::coff

#endif
