//===-- Alpha.h - Top-level interface for Alpha representation --*- C++ -*-===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
// This file contains the entry points for global functions defined in the LLVM
// Alpha back-end.
//
//===----------------------------------------------------------------------===//

#ifndef TARGET_ALPHA_H
#define TARGET_ALPHA_H

#include "MCTargetDesc/AlphaMCTargetDesc.h"
#include "llvm/CodeGen/MachineFunctionAnalysisManager.h"
#include "llvm/CodeGen/MachineFunctionProperties.h"
#include "llvm/CodeGen/SelectionDAGISel.h"
#include "llvm/IR/Analysis.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Target/TargetMachine.h"

namespace llvm {
class AllocaInst;
class AlphaTargetMachine;
class AsmPrinter;
class AsmPrinterHandler;
class Function;
class FunctionPass;
class MCContext;
class MCSymbol;
class MachineFunction;
class PassRegistry;
class StringRef;
class formatted_raw_ostream;

/// Synthesizes NTUW unwind rules from emitted instructions.
std::unique_ptr<AsmPrinterHandler> createAlphaNTUWRuleTracker(AsmPrinter &AP);

/// Returns true if \p Opc can trigger an imprecise arithmetic trap on pre-EV6
/// Alpha implementations (requiring trap-shadow earlyclobber and TRAPB).
bool isAlphaTrappingArithOpcode(unsigned Opc);

  namespace Alpha {
    // These describe LDAx

    static const int IMM_LOW  = -32768;
    static const int IMM_HIGH = 32767;
    static const int IMM_MULT = 65536;
  }

  namespace AlphaII {
    enum TOF : unsigned char {
      MO_NO_FLAG = 0,
      /// Windows COFF dllimport symbol (__imp_<sym>).
      MO_DLLIMPORT = 1,
    };
  }

  class AlphaDAGToDAGISelPass : public SelectionDAGISelPass {
  public:
    AlphaDAGToDAGISelPass(AlphaTargetMachine &TM,
                          CodeGenOptLevel OptLevel = CodeGenOptLevel::Default);
  };

  class AlphaWinEHStatePass
      : public RequiredPassInfoMixin<AlphaWinEHStatePass> {
  public:
    PreservedAnalyses run(Function &F, FunctionAnalysisManager &FAM);
  };

  class AlphaExpandPseudoPass
      : public RequiredPassInfoMixin<AlphaExpandPseudoPass> {
  public:
    PreservedAnalyses run(MachineFunction &MF,
                          MachineFunctionAnalysisManager &MFAM);

    MachineFunctionProperties getRequiredProperties() const {
      return MachineFunctionProperties().setNoVRegs();
    }
  };

  class AlphaBranchSelectorPass
      : public RequiredPassInfoMixin<AlphaBranchSelectorPass> {
  public:
    PreservedAnalyses run(MachineFunction &MF,
                          MachineFunctionAnalysisManager &MFAM);
  };

  class AlphaTrapShadowPass
      : public RequiredPassInfoMixin<AlphaTrapShadowPass> {
  public:
    PreservedAnalyses run(MachineFunction &MF,
                          MachineFunctionAnalysisManager &MFAM);
  };

  class AlphaLLRPPass : public RequiredPassInfoMixin<AlphaLLRPPass> {
  public:
    PreservedAnalyses run(MachineFunction &MF,
                          MachineFunctionAnalysisManager &MFAM);
  };

  FunctionPass *
  createAlphaISelDag(AlphaTargetMachine &TM,
                     CodeGenOptLevel OptLevel = CodeGenOptLevel::Default);
  FunctionPass *createAlphaExpandPseudoPass();
  FunctionPass *createAlphaTrapShadowPass();
  FunctionPass *createAlphaLLRPPass();
  FunctionPass *createAlphaBranchSelectionPass();
  FunctionPass *createAlphaWinEHStatePass();

  void initializeAlphaAsmPrinterPass(PassRegistry &);
  void initializeAlphaDAGToDAGISelLegacyPass(PassRegistry &);
  void initializeAlphaWinEHStateLegacyPass(PassRegistry &);
  void initializeAlphaExpandPseudoLegacyPass(PassRegistry &);
  void initializeAlphaBranchSelectorLegacyPass(PassRegistry &);
  void initializeAlphaTrapShadowLegacyPass(PassRegistry &);
  void initializeAlphaLLRPLegacyPass(PassRegistry &);

  /// Whether \p AI is the Windows C++ EH context record that
  /// AlphaWinEHState allocates.
  bool isAlphaWinCXXEHContext(const AllocaInst &AI);

  /// `<FuncName>$parent_frame_mask`: the mask that llvm.eh.recoverfp applies
  /// to a Windows SEH parent's establisher frame to form its
  /// llvm.localaddress, -(frame alignment) when the parent's frame is
  /// realigned and -1 otherwise (AlphaFrameLowering, isRealigned).
  MCSymbol *getAlphaParentFrameMaskSymbol(MCContext &Ctx, StringRef FuncName);

} // end namespace llvm;

#endif
