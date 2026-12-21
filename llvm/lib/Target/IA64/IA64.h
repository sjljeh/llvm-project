//===-- IA64.h - Top-level interface for IA-64 representation ---*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Top-level pass declarations, target operand flags, and factory entry points
// for the Intel Itanium (IA-64) CodeGen backend (both Legacy and NPM).
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64_H
#define LLVM_LIB_TARGET_IA64_IA64_H

#include "MCTargetDesc/IA64MCTargetDesc.h"
#include "llvm/CodeGen/MachineFunctionAnalysisManager.h"
#include "llvm/CodeGen/MachineFunctionProperties.h"
#include "llvm/CodeGen/SelectionDAGISel.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Target/TargetMachine.h"

namespace llvm {

class FunctionPass;
class IA64InstrInfo;
class IA64Subtarget;
class IA64TargetMachine;
class MachineBasicBlock;
class MachineFunction;
class MachineInstr;
class PassRegistry;
class TargetInstrInfo;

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
/// enabled (-ia64-enable-pipeliner, default true).
bool isIA64PipelinerEnabled();

/// Returns true when IA-64 hardware counted loops (ar.lc + br.cloop) are
/// enabled (-ia64-hardware-loops, default true).
bool isIA64HardwareLoopsEnabled();

/// Expand target pseudos that have no dependency on RSE frame finalization
/// (MOV_IMM64, LOAD_GLOBAL_ADDR/FPTR, FDIV/FSQRT, BR_IND) during
/// ExpandPostRAPseudos so IfConverter and IA64VLIWBundlerScheduler see real ops.
bool expandIA64EarlyPseudo(MachineInstr &MI, const IA64Subtarget &STI,
                           const TargetInstrInfo &TII);

//===----------------------------------------------------------------------===//
// New Pass Manager (NPM) CodeGen Passes
//===----------------------------------------------------------------------===//

class IA64SIMDOptPass : public OptionalPassInfoMixin<IA64SIMDOptPass> {
public:
  PreservedAnalyses run(Function &F, FunctionAnalysisManager &FAM);
};

class IA64DAGToDAGISelPass : public SelectionDAGISelPass {
public:
  IA64DAGToDAGISelPass(IA64TargetMachine &TM,
                       CodeGenOptLevel OptLevel = CodeGenOptLevel::Default);
};

class IA64OptExtPass : public OptionalPassInfoMixin<IA64OptExtPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setIsSSA();
  }
};

class IA64PostIncFoldPass
    : public OptionalPassInfoMixin<IA64PostIncFoldPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setIsSSA();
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

class IA64RSEFrameFinalizerPass
    : public RequiredPassInfoMixin<IA64RSEFrameFinalizerPass> {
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

class IA64VLIWBundlerSchedulerPass
    : public RequiredPassInfoMixin<IA64VLIWBundlerSchedulerPass> {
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
FunctionPass *createIA64SIMDOptPass();
FunctionPass *createIA64OptExtPass();
FunctionPass *createIA64PostIncFoldPass();
FunctionPass *createIA64PrepareIfCvtPass();
FunctionPass *createIA64RSEFrameFinalizerPass();
FunctionPass *createIA64ExpandPseudoPass();
FunctionPass *createIA64VLIWBundlerSchedulerPass();

void initializeIA64AsmPrinterPass(PassRegistry &);
void initializeIA64SIMDOptLegacyPassPass(PassRegistry &);
void initializeIA64DAGToDAGISelLegacyPass(PassRegistry &);
void initializeIA64OptExtLegacyPass(PassRegistry &);
void initializeIA64PostIncFoldLegacyPass(PassRegistry &);
void initializeIA64PrepareIfCvtLegacyPass(PassRegistry &);
void initializeIA64RSEFrameFinalizerLegacyPass(PassRegistry &);
void initializeIA64ExpandPseudoLegacyPass(PassRegistry &);
void initializeIA64VLIWBundlerSchedulerLegacyPass(PassRegistry &);

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64_H
