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
#include "IA64MCInstLower.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/Comdat.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalAlias.h"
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

static bool hasExplicitSectionAttribute(const GlobalVariable *GV) {
  AttributeSet Attrs = GV->getAttributes();
  return Attrs.hasAttribute("bss-section") ||
         Attrs.hasAttribute("data-section") ||
         Attrs.hasAttribute("relro-section") ||
         Attrs.hasAttribute("rodata-section");
}

static bool isCandidateSmallGlobal(const GlobalObject *GO,
                                   unsigned SSThreshold,
                                   bool AllowExplicitShortSections) {
  const auto *GV = dyn_cast<GlobalVariable>(GO);
  if (!GV)
    return false;

  if (GV->isThreadLocal() || GV->hasComdat() ||
      hasExplicitSectionAttribute(GV))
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
  IsLargeCodeModel = (TM.getCodeModel() == CodeModel::Large);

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
  return !IsLargeCodeModel && Size > 0 && Size <= SSThreshold;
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
    const Function *F, StringRef SectionSuffix) const {
  if (C && !Kind.isReadOnlyWithRel() &&
      isInSmallSection(DL.getTypeAllocSize(C->getType())))
    return SmallRODataSection;

  return TargetLoweringObjectFileELF::getSectionForConstant(
      DL, Kind, C, Alignment, F, SectionSuffix);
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
  LocalFunctionSymbols.clear();

  SSThreshold = readSmallDataLimit(M, /*DefaultLimit=*/8);
  IsLargeCodeModel = (TM.getCodeModel() == CodeModel::Large);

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

MCSymbol *IA64WinCOFFTargetObjectFile::getTargetSymbol(
    const GlobalValue *GV, const TargetMachine &TM) const {
  // A C static function named data otherwise gets the code-entry symbol .data,
  // colliding with the COFF section symbol. Internal definitions need no public
  // spelling: give their descriptors unique private names, and let normal
  // IA-64 lowering derive the corresponding dot-prefixed code symbols. Keep
  // explicit COMDAT leaders unchanged so their group keys remain consistent.
  const auto *F = dyn_cast<Function>(GV);
  if (F && F->hasInternalLinkage() && !F->hasComdat()) {
    MCSymbol *&Sym = LocalFunctionSymbols[GV];
    if (!Sym)
      // Intern the name: the COFF streamer looks up the descriptor again when
      // it closes the dot-prefixed procedure. An uninterned temporary would
      // leave address-taking references bound to a different, undefined symbol.
      Sym = getContext().createBlockSymbol(
          "ia64_func" + Twine(LocalFunctionSymbols.size()), /*AlwaysEmit=*/true);
    return Sym;
  }
  return nullptr;
}

bool IA64WinCOFFTargetObjectFile::isInSmallSection(uint64_t Size) const {
  return !IsLargeCodeModel && Size > 0 && Size <= SSThreshold;
}

bool IA64WinCOFFTargetObjectFile::isSmallReadOnlyComdat(
    const GlobalObject *GO) const {
  if (IsLargeCodeModel || SSThreshold == 0 ||
      getContext().getTargetTriple().isOSCygMing())
    return false;
  const auto *GV = dyn_cast<GlobalVariable>(GO);
  if (!GV || !GV->hasComdat() || !GV->isConstant() || !GV->hasInitializer() ||
      GV->hasSection() || hasExplicitSectionAttribute(GV) ||
      GV->isThreadLocal() || GV->hasDLLImportStorageClass() ||
      GV->hasExternalWeakLinkage() || GV->hasAvailableExternallyLinkage() ||
      GV->hasPrivateLinkage())
    return false;
  // Standalone SelectionKind::Any COMDATs keyed on this global (such as
  // mergeable string literals and small inline/ODR read-only constants)
  // without relocations match the Windows IA-64 small-data ABI convention
  // (.srdata with IMAGE_SCN_GPREL | IMAGE_SCN_LNK_COMDAT) so they can be
  // addressed with a single GPREL22 addl instruction.
  const Comdat *C = GV->getComdat();
  if (C->getSelectionKind() != Comdat::Any || C->getName() != GV->getName())
    return false;
  if (GV->getInitializer()->needsRelocation())
    return false;
  Type *Ty = GV->getValueType();
  if (!Ty->isSized())
    return false;
  uint64_t Size = GV->getDataLayout().getTypeAllocSize(Ty);
  if (Size == 0 || Size > SSThreshold)
    return false;
  if (MaybeAlign A = GV->getAlign(); A && A->value() > SSThreshold)
    return false;
  return GV->hasInternalLinkage() || GV->hasExternalLinkage() ||
         GV->hasLinkOnceODRLinkage() || GV->hasWeakODRLinkage();
}

bool IA64WinCOFFTargetObjectFile::isGlobalInSmallSection(
    const GlobalObject *GO, const TargetMachine &TM) const {
  if (IsLargeCodeModel)
    return false;
  return isCandidateSmallGlobal(GO, SSThreshold,
                                /*AllowExplicitShortSections=*/true);
}

static MCSection *rekeyIA64FunctionCOMDAT(MCContext &Ctx, MCSection *Sec,
                                          const GlobalObject *GO,
                                          const TargetMachine &TM) {
  auto *COFFSec = static_cast<MCSectionCOFF *>(Sec);
  if (!COFFSec || !COFFSec->getCOMDATSymbol())
    return Sec;

  bool IsFuncCOMDAT = false;
  if (GO->hasComdat()) {
    // When GO belongs to an explicit COMDAT group, determine whether the group
    // is a function COMDAT strictly from its leader symbol (never prepend `.`
    // to a GlobalVariable COMDAT leader even if GO is a Function in that group).
    const Comdat *C = GO->getComdat();
    if (const GlobalValue *Leader =
            GO->getParent()->getNamedValue(C->getName())) {
      if (const auto *GA = dyn_cast<GlobalAlias>(Leader))
        Leader = GA->getAliaseeObject();
      IsFuncCOMDAT = isa_and_nonnull<Function>(Leader);
    }
  } else {
    IsFuncCOMDAT = isa<Function>(GO);
  }
  if (!IsFuncCOMDAT)
    return Sec;

  // Windows IA-64 PE/COFF dual-symbol convention: function code sections define
  // `.foo` (code entry) while `foo` is the separate 16-byte .rdata Plabel
  // COMDAT. Key function `.text` COMDATs (and sections associated with them) on
  // `.foo` so the COMDAT leader symbol lives in `.text` and never collides with
  // the `.rdata` Plabel COMDAT `foo`.
  StringRef BaseName = COFFSec->getCOMDATSymbol()->getName();
  if (isa<Function>(GO) && GO->hasLocalLinkage())
    BaseName = TM.getSymbol(GO)->getName();
  if (IA64MCInstLower::isCodeOnlyDotSymbol(BaseName))
    return Sec;

  SmallString<256> CodeKey(".");
  CodeKey += BaseName;
  return Ctx.getCOFFSection(COFFSec->getName(), COFFSec->getCharacteristics(),
                            CodeKey, COFFSec->getSelection(),
                            COFFSec->getUniqueID());
}

MCSection *IA64WinCOFFTargetObjectFile::getExplicitSectionGlobal(
    const GlobalObject *GO, SectionKind Kind, const TargetMachine &TM) const {
  MCSection *Sec =
      TargetLoweringObjectFileCOFF::getExplicitSectionGlobal(GO, Kind, TM);
  return rekeyIA64FunctionCOMDAT(getContext(), Sec, GO, TM);
}

MCSection *IA64WinCOFFTargetObjectFile::SelectSectionForGlobal(
    const GlobalObject *GO, SectionKind Kind, const TargetMachine &TM) const {
  if (!Kind.isThreadLocal() && !Kind.isMetadata()) {
    if (Kind.isReadOnly() && !Kind.isReadOnlyWithRel() &&
        isSmallReadOnlyComdat(GO)) {
      unsigned Characteristics = COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                                 COFF::IMAGE_SCN_MEM_READ |
                                 COFF::IMAGE_SCN_GPREL |
                                 COFF::IMAGE_SCN_LNK_COMDAT;
      unsigned UniqueID = TM.getDataSections() ? NextSmallUniqueID++
                                               : MCSection::NonUniqueID;
      MCSymbol *Sym = TM.getSymbol(GO);
      return getContext().getCOFFSection(".srdata", Characteristics,
                                         Sym->getName(),
                                         COFF::IMAGE_COMDAT_SELECT_ANY,
                                         UniqueID);
    }
    if (isGlobalInSmallSection(GO, TM)) {
      if (Kind.isBSS())
        return SmallBSSSection;
      if (Kind.isData())
        return SmallDataSection;
      if (Kind.isReadOnly() && !Kind.isReadOnlyWithRel())
        return SmallRODataSection;
    }
  }

  MCSection *Sec =
      TargetLoweringObjectFileCOFF::SelectSectionForGlobal(GO, Kind, TM);
  return rekeyIA64FunctionCOMDAT(getContext(), Sec, GO, TM);
}

MCSection *IA64WinCOFFTargetObjectFile::getSectionForJumpTable(
    const Function &F, const TargetMachine &TM) const {
  MCSection *Sec =
      TargetLoweringObjectFileCOFF::getSectionForJumpTable(F, TM);
  return rekeyIA64FunctionCOMDAT(getContext(), Sec, &F, TM);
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
