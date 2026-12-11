//===-- IA64.h - Top-level interface for IA-64 representation ---*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Top-level pass declarations, target operand flags, and factory entry points
// for the Intel Itanium (IA-64) CodeGen backend (both Legacy and LLVM 24 NPM).
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64_H
#define LLVM_LIB_TARGET_IA64_IA64_H

#include "MCTargetDesc/IA64MCTargetDesc.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/CodeGen/MachineFunctionAnalysisManager.h"
#include "llvm/CodeGen/MachineFunctionProperties.h"
#include "llvm/CodeGen/SelectionDAGISel.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Target/TargetMachine.h"

namespace llvm {

class FunctionPass;
class IA64TargetMachine;
class MachineBasicBlock;
class MachineFunction;
class PassRegistry;

namespace IA64II {

/// Target-specific MachineOperand flags for IA-64 symbol references.
enum TOF : unsigned char {
  MO_NO_FLAG = 0,
  /// GP-relative small data (@gprel(sym)).
  MO_GPREL = 1,
  /// Linkage table offset (@ltoff(sym), Windows COFF .srdata / ELF GOT).
  MO_LTOFF = 2,
  /// ELF linker-relaxable linkage table offset (@ltoffx(sym) + ld8.mov).
  MO_LTOFFX = 3,
  /// Function descriptor (@fptr(fn)).
  MO_FPTR = 4,
  /// Linkage table offset to function descriptor (@ltoff(@fptr(fn))).
  MO_LTOFF_FPTR = 5,
  /// Image-base relative RVA (@imagerel(sym), Windows COFF DIR32NB).
  MO_IMGREL = 6,
  /// Section-relative offset (@secrel(sym), Windows TLS / CodeView).
  MO_SECREL = 7,
  /// ELF Thread-Pointer relative offset (@tprel(sym)).
  MO_TPREL = 8,
  /// ELF GOT slot for initial-exec TLS (@ltoff(@tprel(sym))).
  MO_LTOFF_TPREL = 9,
  /// Windows COFF dllimport symbol (__imp_<sym>).
  MO_DLLIMPORT = 10,
  /// Direct call target (Windows emits .<fn> code entry; ELF emits <fn>).
  MO_CALL_TARGET = 11,
  /// ELF GOT slot for dynamic TLS module ID (@ltoff(@dtpmod(sym))).
  MO_LTOFF_DTPMOD = 12,
  /// ELF GOT slot for dynamic TLS offset (@ltoff(@dtprel(sym))).
  MO_LTOFF_DTPREL = 13,
  /// ELF dynamic TLS offset (@dtprel(sym)).
  MO_DTPREL = 14,
};

} // end namespace IA64II

//===----------------------------------------------------------------------===//
// Target-Wide EPIC Pipeline Option Queries
//===----------------------------------------------------------------------===//

/// Returns true when IA-64 post-RA if-conversion (predication) is enabled
/// (-ia64-enable-ifcvt, default true).
bool isIA64IfCvtEnabled();

/// Returns true when IA-64 Swing Modulo Scheduling (MachinePipeliner) is
/// enabled (-ia64-enable-pipeliner, default true at -O2/-O3).
bool isIA64PipelinerEnabled();

/// Returns true when IA-64 rotating-register br.ctop software pipelining is
/// enabled (-ia64-enable-rotating-swp, default true at -O2/-O3).
bool isIA64RotatingSWPEnabled();

/// Pre-RSE read-only planner computing the rotating GR bank size (`RequiredRotGRs`,
/// a multiple of 8), whether callee-saved `pr` must be saved (`NeedsPrSave`),
/// and optionally the set of loop MBBs slated for `br.ctop` rotation.
bool analyzeIA64RotatingSWPFunction(
    const MachineFunction &MF, unsigned &RequiredRotGRs, bool &NeedsPrSave,
    SmallPtrSetImpl<const MachineBasicBlock *> *RotLoopMBBs = nullptr);

//===----------------------------------------------------------------------===//
// LLVM 24 New Pass Manager (NPM) CodeGen Passes
//===----------------------------------------------------------------------===//

class IA64DAGToDAGISelPass : public SelectionDAGISelPass {
public:
  IA64DAGToDAGISelPass(IA64TargetMachine &TM,
                       CodeGenOptLevel OptLevel = CodeGenOptLevel::Default);
};

class IA64ParallelComparesPass
    : public OptionalPassInfoMixin<IA64ParallelComparesPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setIsSSA();
  }
};

class IA64SinkTrivialAddrPass
    : public OptionalPassInfoMixin<IA64SinkTrivialAddrPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setIsSSA();
  }
};

class IA64RegAllocHintsPass
    : public OptionalPassInfoMixin<IA64RegAllocHintsPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setIsSSA();
  }
};

class IA64ExpandPreSchedPseudoPass
    : public RequiredPassInfoMixin<IA64ExpandPreSchedPseudoPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

class IA64PrepareIfCvtPass
    : public OptionalPassInfoMixin<IA64PrepareIfCvtPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

class IA64CleanupIfCvtPredsPass
    : public OptionalPassInfoMixin<IA64CleanupIfCvtPredsPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

class IA64ControlSpecPass
    : public OptionalPassInfoMixin<IA64ControlSpecPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

class IA64DataSpecPass : public OptionalPassInfoMixin<IA64DataSpecPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

class IA64LoadPairOptPass
    : public OptionalPassInfoMixin<IA64LoadPairOptPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

class IA64RSEFrameFinalizerPass
    : public RequiredPassInfoMixin<IA64RSEFrameFinalizerPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

class IA64RotatingSWPPass
    : public OptionalPassInfoMixin<IA64RotatingSWPPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

class IA64ExpandPseudoPass
    : public RequiredPassInfoMixin<IA64ExpandPseudoPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

class IA64StopBitPass : public RequiredPassInfoMixin<IA64StopBitPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

class IA64EmitRecoveryBlocksPass
    : public RequiredPassInfoMixin<IA64EmitRecoveryBlocksPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

class IA64BundlerPass : public RequiredPassInfoMixin<IA64BundlerPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

//===----------------------------------------------------------------------===//
// Legacy Pass Manager Factories & Initializers
//===----------------------------------------------------------------------===//

FunctionPass *
createIA64ISelDag(IA64TargetMachine &TM,
                  CodeGenOptLevel OptLevel = CodeGenOptLevel::Default);
FunctionPass *createIA64ParallelComparesPass();
FunctionPass *createIA64SinkTrivialAddrPass();
FunctionPass *createIA64RegAllocHintsPass();
FunctionPass *createIA64ExpandPreSchedPseudoPass();
FunctionPass *createIA64PrepareIfCvtPass();
FunctionPass *createIA64CleanupIfCvtPredsPass();
FunctionPass *createIA64ControlSpecPass();
FunctionPass *createIA64DataSpecPass();
FunctionPass *createIA64LoadPairOptPass();
FunctionPass *createIA64RSEFrameFinalizerPass();
FunctionPass *createIA64RotatingSWPPass();
FunctionPass *createIA64ExpandPseudoPass();
FunctionPass *createIA64StopBitPass();
FunctionPass *createIA64EmitRecoveryBlocksPass();
FunctionPass *createIA64BundlerPass();

void initializeIA64AsmPrinterPass(PassRegistry &);
void initializeIA64DAGToDAGISelLegacyPass(PassRegistry &);
void initializeIA64ParallelComparesLegacyPass(PassRegistry &);
void initializeIA64SinkTrivialAddrLegacyPass(PassRegistry &);
void initializeIA64RegAllocHintsLegacyPass(PassRegistry &);
void initializeIA64ExpandPreSchedPseudoLegacyPass(PassRegistry &);
void initializeIA64PrepareIfCvtLegacyPass(PassRegistry &);
void initializeIA64CleanupIfCvtPredsLegacyPass(PassRegistry &);
void initializeIA64ControlSpecLegacyPass(PassRegistry &);
void initializeIA64DataSpecLegacyPass(PassRegistry &);
void initializeIA64LoadPairOptLegacyPass(PassRegistry &);
void initializeIA64RSEFrameFinalizerLegacyPass(PassRegistry &);
void initializeIA64RotatingSWPLegacyPass(PassRegistry &);
void initializeIA64ExpandPseudoLegacyPass(PassRegistry &);
void initializeIA64StopBitLegacyPass(PassRegistry &);
void initializeIA64EmitRecoveryBlocksLegacyPass(PassRegistry &);
void initializeIA64BundlerLegacyPass(PassRegistry &);

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64_H
