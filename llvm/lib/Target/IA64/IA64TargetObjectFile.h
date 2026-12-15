//===-- IA64TargetObjectFile.h - IA-64 Object Info --------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Declares IA-64 ELF64 (SHF_IA_64_SHORT .sdata/.sbss/.srodata) and Windows
// PE/COFF (IMAGE_SCN_GPREL .sdata/.sbss/.srdata) TargetLoweringObjectFile
// implementations supporting GP-relative short data for globals <= 8 bytes.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64TARGETOBJECTFILE_H
#define LLVM_LIB_TARGET_IA64_IA64TARGETOBJECTFILE_H

#include "llvm/ADT/DenseMap.h"
#include "llvm/CodeGen/TargetLoweringObjectFileImpl.h"

namespace llvm {

/// ELF64 TargetLoweringObjectFile for Linux / SysV IA-64.
class IA64ELFTargetObjectFile : public TargetLoweringObjectFileELF {
  MCSection *SmallDataSection = nullptr;
  MCSection *SmallBSSSection = nullptr;
  MCSection *SmallRODataSection = nullptr;
  unsigned SSThreshold = 8;
  bool IsLargeCodeModel = false;

public:
  unsigned getTextSectionAlignment() const override { return 16; }

  void initialize(MCContext &Ctx, const TargetMachine &TM,
                  const Module &M) override;

  bool isInSmallSection(uint64_t Size) const;
  bool isGlobalInSmallSection(const GlobalObject *GO,
                              const TargetMachine &TM) const;

  MCSection *SelectSectionForGlobal(const GlobalObject *GO, SectionKind Kind,
                                    const TargetMachine &TM) const override;

  bool shouldPutJumpTableInFunctionSection(bool UsesLabelDifference,
                                           const Function &F) const override {
    return false;
  }

  using TargetLoweringObjectFileELF::getSectionForConstant;
  MCSection *getSectionForConstant(const DataLayout &DL, SectionKind Kind,
                                   const Constant *C, Align &Alignment,
                                   const Function *F,
                                   StringRef SectionSuffix) const override;
  MCSection *getSectionForConstant(const DataLayout &DL, SectionKind Kind,
                                   const Constant *C, Align &Alignment,
                                   const Function *F) const override;
};

/// PE/COFF TargetLoweringObjectFile for Windows IA-64.
class IA64WinCOFFTargetObjectFile : public TargetLoweringObjectFileCOFF {
  MCSection *SmallDataSection = nullptr;
  MCSection *SmallBSSSection = nullptr;
  MCSection *SmallRODataSection = nullptr;
  unsigned SSThreshold = 8;
  bool IsLargeCodeModel = false;
  mutable unsigned NextSmallUniqueID = 0;
  mutable DenseMap<const GlobalValue *, MCSymbol *> LocalFunctionSymbols;

public:
  unsigned getTextSectionAlignment() const override { return 16; }

  void initialize(MCContext &Ctx, const TargetMachine &TM,
                  const Module &M) override;

  MCSymbol *getTargetSymbol(const GlobalValue *GV,
                            const TargetMachine &TM) const override;

  bool isInSmallSection(uint64_t Size) const;
  bool isSmallReadOnlyComdat(const GlobalObject *GO) const;
  bool isGlobalInSmallSection(const GlobalObject *GO,
                              const TargetMachine &TM) const;

  MCSection *getExplicitSectionGlobal(const GlobalObject *GO, SectionKind Kind,
                                      const TargetMachine &TM) const override;

  MCSection *SelectSectionForGlobal(const GlobalObject *GO, SectionKind Kind,
                                    const TargetMachine &TM) const override;

  MCSection *getSectionForJumpTable(const Function &F,
                                    const TargetMachine &TM) const override;

  bool shouldPutJumpTableInFunctionSection(bool UsesLabelDifference,
                                           const Function &F) const override {
    return false;
  }

  using TargetLoweringObjectFileCOFF::getSectionForConstant;
  MCSection *getSectionForConstant(const DataLayout &DL, SectionKind Kind,
                                   const Constant *C, Align &Alignment,
                                   const Function *F) const override;
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64TARGETOBJECTFILE_H
