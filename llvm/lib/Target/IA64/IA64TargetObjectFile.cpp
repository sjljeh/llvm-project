//===-- IA64TargetObjectFile.cpp - IA-64 Object Info ----------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements IA64ELFTargetObjectFile and IA64WinCOFFTargetObjectFile for
// GP-relative small data section placement (<= 8 bytes by default).
//
//===----------------------------------------------------------------------===//

#include "IA64TargetObjectFile.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCSectionCOFF.h"
#include "llvm/MC/MCSectionELF.h"
#include "llvm/Target/TargetMachine.h"

using namespace llvm;

static unsigned readSmallDataLimit(const Module &M, unsigned DefaultLimit) {
  SmallVector<Module::ModuleFlagEntry, 8> ModuleFlags;
  M.getModuleFlagsMetadata(ModuleFlags);
  for (const auto &MFE : ModuleFlags) {
    if (MFE.Key->getString() == "SmallDataLimit") {
      if (const auto *CI = mdconst::dyn_extract<ConstantInt>(MFE.Val))
        return static_cast<unsigned>(CI->getZExtValue());
    }
  }
  return DefaultLimit;
}

static bool isCandidateSmallGlobal(const GlobalObject *GO,
                                   unsigned SSThreshold,
                                   bool AllowExplicitShortSections) {
  const auto *GV = dyn_cast<GlobalVariable>(GO);
  if (!GV)
    return false;

  if (GV->isThreadLocal() || GV->hasComdat())
    return false;

  if (GV->hasSection()) {
    if (!AllowExplicitShortSections)
      return false;
    StringRef Sec = GV->getSection();
    return Sec == ".sdata" || Sec == ".sbss" || Sec == ".srodata" ||
           Sec == ".srdata";
  }

  if ((GV->hasExternalLinkage() && GV->isDeclaration()) ||
      GV->hasCommonLinkage())
    return false;

  Type *Ty = GV->getValueType();
  if (!Ty->isSized())
    return false;

  uint64_t Size = GV->getDataLayout().getTypeAllocSize(Ty);
  return Size > 0 && Size <= SSThreshold;
}

//===----------------------------------------------------------------------===//
// IA64ELFTargetObjectFile
//===----------------------------------------------------------------------===//

void IA64ELFTargetObjectFile::initialize(MCContext &Ctx,
                                         const TargetMachine &TM,
                                         const Module &M) {
  TargetLoweringObjectFileELF::initialize(Ctx, TM, M);

  SSThreshold = readSmallDataLimit(M, /*DefaultLimit=*/8);

  SmallDataSection = getContext().getELFSection(
      ".sdata", ELF::SHT_PROGBITS,
      ELF::SHF_WRITE | ELF::SHF_ALLOC | ELF::SHF_IA_64_SHORT);
  SmallBSSSection = getContext().getELFSection(
      ".sbss", ELF::SHT_NOBITS,
      ELF::SHF_WRITE | ELF::SHF_ALLOC | ELF::SHF_IA_64_SHORT);
  SmallRODataSection = getContext().getELFSection(
      ".srodata", ELF::SHT_PROGBITS, ELF::SHF_ALLOC | ELF::SHF_IA_64_SHORT);
}

bool IA64ELFTargetObjectFile::isInSmallSection(uint64_t Size) const {
  return Size > 0 && Size <= SSThreshold;
}

bool IA64ELFTargetObjectFile::isGlobalInSmallSection(
    const GlobalObject *GO, const TargetMachine &TM) const {
  return isCandidateSmallGlobal(GO, SSThreshold,
                                /*AllowExplicitShortSections=*/true);
}

MCSection *IA64ELFTargetObjectFile::SelectSectionForGlobal(
    const GlobalObject *GO, SectionKind Kind, const TargetMachine &TM) const {
  if (!Kind.isThreadLocal() && !Kind.isMetadata() &&
      isGlobalInSmallSection(GO, TM)) {
    bool EmitUnique = TM.getDataSections() && !GO->hasSection();
    if (Kind.isBSS()) {
      if (EmitUnique) {
        SmallString<128> Name(".sbss.");
        Name.append(GO->getName());
        return getContext().getELFSection(
            Name.str(), ELF::SHT_NOBITS,
            ELF::SHF_WRITE | ELF::SHF_ALLOC | ELF::SHF_IA_64_SHORT);
      }
      return SmallBSSSection;
    }
    if (Kind.isData()) {
      if (EmitUnique) {
        SmallString<128> Name(".sdata.");
        Name.append(GO->getName());
        return getContext().getELFSection(
            Name.str(), ELF::SHT_PROGBITS,
            ELF::SHF_WRITE | ELF::SHF_ALLOC | ELF::SHF_IA_64_SHORT);
      }
      return SmallDataSection;
    }
    if (Kind.isReadOnly() && !Kind.isReadOnlyWithRel()) {
      if (EmitUnique) {
        SmallString<128> Name(".srodata.");
        Name.append(GO->getName());
        return getContext().getELFSection(
            Name.str(), ELF::SHT_PROGBITS,
            ELF::SHF_ALLOC | ELF::SHF_IA_64_SHORT);
      }
      return SmallRODataSection;
    }
  }

  return TargetLoweringObjectFileELF::SelectSectionForGlobal(GO, Kind, TM);
}

MCSection *IA64ELFTargetObjectFile::getSectionForConstant(
    const DataLayout &DL, SectionKind Kind, const Constant *C, Align &Alignment,
    const Function *F) const {
  if (C && !Kind.isReadOnlyWithRel() &&
      isInSmallSection(DL.getTypeAllocSize(C->getType())))
    return SmallRODataSection;

  return TargetLoweringObjectFileELF::getSectionForConstant(DL, Kind, C,
                                                            Alignment, F);
}

//===----------------------------------------------------------------------===//
// IA64WinCOFFTargetObjectFile
//===----------------------------------------------------------------------===//

void IA64WinCOFFTargetObjectFile::initialize(MCContext &Ctx,
                                             const TargetMachine &TM,
                                             const Module &M) {
  TargetLoweringObjectFileCOFF::initialize(Ctx, TM, M);

  SSThreshold = readSmallDataLimit(M, /*DefaultLimit=*/8);

  SmallDataSection = getContext().getCOFFSection(
      ".sdata", COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                    COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE |
                    COFF::IMAGE_SCN_GPREL);
  SmallBSSSection = getContext().getCOFFSection(
      ".sbss", COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA |
                   COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE |
                   COFF::IMAGE_SCN_GPREL);
  SmallRODataSection = getContext().getCOFFSection(
      ".srdata", COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                     COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_GPREL);
}

bool IA64WinCOFFTargetObjectFile::isInSmallSection(uint64_t Size) const {
  return Size > 0 && Size <= SSThreshold;
}

bool IA64WinCOFFTargetObjectFile::isGlobalInSmallSection(
    const GlobalObject *GO, const TargetMachine &TM) const {
  return isCandidateSmallGlobal(GO, SSThreshold,
                                /*AllowExplicitShortSections=*/true);
}

MCSection *IA64WinCOFFTargetObjectFile::SelectSectionForGlobal(
    const GlobalObject *GO, SectionKind Kind, const TargetMachine &TM) const {
  if (!Kind.isThreadLocal() && !Kind.isMetadata() &&
      isGlobalInSmallSection(GO, TM)) {
    if (Kind.isBSS())
      return SmallBSSSection;
    if (Kind.isData())
      return SmallDataSection;
    if (Kind.isReadOnly() && !Kind.isReadOnlyWithRel())
      return SmallRODataSection;
  }

  return TargetLoweringObjectFileCOFF::SelectSectionForGlobal(GO, Kind, TM);
}

MCSection *IA64WinCOFFTargetObjectFile::getSectionForConstant(
    const DataLayout &DL, SectionKind Kind, const Constant *C, Align &Alignment,
    const Function *F) const {
  if (C && !Kind.isReadOnlyWithRel() &&
      isInSmallSection(DL.getTypeAllocSize(C->getType())))
    return SmallRODataSection;

  return TargetLoweringObjectFileCOFF::getSectionForConstant(DL, Kind, C,
                                                             Alignment, F);
}
