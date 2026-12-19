//===-- AlphaTrapShadow.cpp - Alpha IEEE FP Trap Shadow / TRAPB Pass ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Enforces Alpha Architecture Reference Manual (4th Ed., Section 4.7.7.3 &
// Appendix B) trap-shadow rules on pre-EV6 implementations (EV4/EV45/EV5/
// EV56/PCA56) that deliver imprecise arithmetic traps, or when strictfp is
// requested:
//   - Track two physical register bitsets per basic block:
//       * TrapDests: destinations of active trapping arithmetic instructions.
//       * ShadowReads: source operands of ALL instructions executed while a
//         trap shadow is open.
//   - Coalesce independent trapping arithmetic operations under a single TRAPB.
//   - Emit EXCB before any FPCR access (MF_FPCR/MT_FPCR) when a trapping op
//     is pending (Alpha ARM 4.7.7.6 / 4.10.6), even on precise-trap CPUs.
//   - Close an open trap shadow with TRAPB before:
//       * branches, calls, returns, terminators, inline asm, stores,
//         FrameDestroy, memory barriers, PALcode/trap instructions, or block
//         fallthrough exit;
//       * any instruction writing a register in TrapDests (WAW) or ShadowReads
//         (WAR);
//       * any self-modifying instruction (defining a register it also reads)
//         so OS trap-handler restart at trigger_PC + 4 remains idempotent.
//
//===----------------------------------------------------------------------===//

#include "Alpha.h"
#include "AlphaSubtarget.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/IR/Function.h"

using namespace llvm;

#define DEBUG_TYPE "alpha-trap-shadow"

static bool isFPCROp(unsigned Opc) {
  switch (Opc) {
  case Alpha::MF_FPCR:
  case Alpha::MT_FPCR:
  case Alpha::MF_FPCR3:
  case Alpha::MT_FPCR3:
    return true;
  default:
    return false;
  }
}

#define ALPHA_FP_SU_CASES(OP)                                                  \
  case Alpha::OP:                                                              \
  case Alpha::OP##_U:                                                          \
  case Alpha::OP##_UC:                                                         \
  case Alpha::OP##_UM:                                                         \
  case Alpha::OP##_UD:                                                         \
  case Alpha::OP##_SUC:                                                        \
  case Alpha::OP##_SUM:                                                        \
  case Alpha::OP##_SUD:                                                        \
  case Alpha::OP##_SUI:                                                        \
  case Alpha::OP##_SUIC:                                                       \
  case Alpha::OP##_SUIM:                                                       \
  case Alpha::OP##_SUID:

#define ALPHA_FP_BASE_TRAP_CASES(OP)                                           \
  case Alpha::OP##_U:                                                          \
  case Alpha::OP##_UC:                                                         \
  case Alpha::OP##_UM:                                                         \
  case Alpha::OP##_UD:                                                         \
  case Alpha::OP##_SU:                                                         \
  case Alpha::OP##_SUC:                                                        \
  case Alpha::OP##_SUM:                                                        \
  case Alpha::OP##_SUD:                                                        \
  case Alpha::OP##_SUI:                                                        \
  case Alpha::OP##_SUIC:                                                       \
  case Alpha::OP##_SUIM:                                                       \
  case Alpha::OP##_SUID:

#define ALPHA_FP_V_CASES(OP)                                                   \
  case Alpha::OP:                                                              \
  case Alpha::OP##_V:                                                          \
  case Alpha::OP##_VC:                                                         \
  case Alpha::OP##_VM:                                                         \
  case Alpha::OP##_VD:                                                         \
  case Alpha::OP##_SV:                                                         \
  case Alpha::OP##_SVM:                                                        \
  case Alpha::OP##_SVD:                                                        \
  case Alpha::OP##_SVI:                                                        \
  case Alpha::OP##_SVIC:                                                       \
  case Alpha::OP##_SVIM:                                                       \
  case Alpha::OP##_SVID:

bool llvm::isAlphaTrappingArithOpcode(unsigned Opc) {
  switch (Opc) {
  // IEEE S_floating & T_floating arithmetic with software/underflow traps.
  ALPHA_FP_SU_CASES(ADDS)
  ALPHA_FP_SU_CASES(SUBS)
  ALPHA_FP_SU_CASES(MULS)
  ALPHA_FP_SU_CASES(DIVS)
  ALPHA_FP_SU_CASES(SQRTS)
  ALPHA_FP_SU_CASES(ADDT)
  ALPHA_FP_SU_CASES(SUBT)
  ALPHA_FP_SU_CASES(MULT)
  ALPHA_FP_SU_CASES(DIVT)
  ALPHA_FP_SU_CASES(SQRTT)
  ALPHA_FP_SU_CASES(CVTTS)
  // Integer-to-floating conversions trap only when /u, /su, or /sui is set
  // (Alpha ARM Section 4.10.4).
  ALPHA_FP_BASE_TRAP_CASES(CVTQS)
  ALPHA_FP_BASE_TRAP_CASES(CVTQT)
  // Floating-to-integer conversions with /v, /sv, /svi.
  ALPHA_FP_V_CASES(CVTTQ)
  // IEEE S->T conversion with /s, Q->L overflow conversions, and /su compares.
  case Alpha::CVTST:
  case Alpha::CVTQL_V:
  case Alpha::CVTQL_SV:
  case Alpha::CMPTEQ:
  case Alpha::CMPTLT:
  case Alpha::CMPTLE:
  case Alpha::CMPTUN:
  case Alpha::CMPTEQs:
  case Alpha::CMPTLTs:
  case Alpha::CMPTLEs:
  case Alpha::CMPTUNs:
  // Integer arithmetic with overflow trap (/v, Alpha ARM Section 4.4).
  case Alpha::ADDLVr:
  case Alpha::ADDLVi:
  case Alpha::ADDQVr:
  case Alpha::ADDQVi:
  case Alpha::SUBLVr:
  case Alpha::SUBLVi:
  case Alpha::SUBQVr:
  case Alpha::SUBQVi:
  case Alpha::MULLVr:
  case Alpha::MULLVi:
  case Alpha::MULQVr:
  case Alpha::MULQVi:
    return true;
  default:
    return false;
  }
}

#undef ALPHA_FP_SU_CASES
#undef ALPHA_FP_BASE_TRAP_CASES
#undef ALPHA_FP_V_CASES

static bool runAlphaTrapShadow(MachineFunction &MF) {
  const AlphaSubtarget &STI = MF.getSubtarget<AlphaSubtarget>();
  bool StrictFP = MF.getFunction().hasFnAttribute(Attribute::StrictFP);
  bool NeedsTrapShadow = !STI.hasPreciseTrap() || StrictFP;

  const TargetInstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo &TRI = *STI.getRegisterInfo();
  bool Changed = false;
  const unsigned NumRegs = TRI.getNumRegs();
  SmallBitVector TrapDests(NumRegs);
  SmallBitVector ShadowReads(NumRegs);

  auto isTrackedReg = [NumRegs](Register R) {
    return R.isPhysical() && R != Alpha::F31 && R != Alpha::R31 &&
           R.id() < NumRegs;
  };

  for (MachineBasicBlock &MBB : MF) {
    bool PendingTrap = false;
    TrapDests.reset();
    ShadowReads.reset();

    auto closeShadow = [&](MachineBasicBlock::iterator Pos, DebugLoc DL,
                           unsigned BarrierOpc) {
      BuildMI(MBB, Pos, DL, TII.get(BarrierOpc));
      Changed = true;
      PendingTrap = false;
      TrapDests.reset();
      ShadowReads.reset();
    };

    for (auto I = MBB.begin(), E = MBB.end(); I != E; ++I) {
      MachineInstr &MI = *I;
      if (MI.isEHLabel()) {
        // Never allow an imprecise arithmetic trap to bleed across an EH scope
        // boundary (NT Alpha RTL requires TRAPB before leaving a try scope).
        if (PendingTrap && NeedsTrapShadow)
          closeShadow(I, MI.getDebugLoc(), Alpha::TRAPB);
        continue;
      }
      if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition() ||
          MI.isImplicitDef() || MI.isKill())
        continue;

      unsigned Opc = MI.getOpcode();
      if (Opc == Alpha::TRAPB || Opc == Alpha::EXCB) {
        PendingTrap = false;
        TrapDests.reset();
        ShadowReads.reset();
        continue;
      }

      // FPCR accesses always require EXCB if a trapping arithmetic instruction
      // is pending (Alpha ARM Sections 4.7.7.6 & 4.10.6).
      if (isFPCROp(Opc)) {
        if (PendingTrap)
          closeShadow(I, MI.getDebugLoc(), Alpha::EXCB);
        continue;
      }

      if (PendingTrap && NeedsTrapShadow) {
        bool MustClose = MI.isBranch() || MI.isCall() || MI.isReturn() ||
                         MI.isTerminator() || MI.isInlineAsm() ||
                         MI.mayStore() ||
                         MI.getFlag(MachineInstr::FrameDestroy) ||
                         Opc == Alpha::MB || Opc == Alpha::WMB ||
                         Opc == Alpha::CALL_PAL || Opc == Alpha::RDUNIQUE ||
                         Opc == Alpha::RDTEB || Opc == Alpha::RDTEB32 ||
                         Opc == Alpha::GENTRAP;

        if (!MustClose) {
          for (const MachineOperand &MO : MI.operands()) {
            if (!MO.isReg() || !MO.isDef())
              continue;
            Register R = MO.getReg();
            if (!isTrackedReg(R))
              continue;
            // Close before WAW on an active trapping destination or WAR on any
            // source register read inside the open shadow.
            if (TrapDests.test(R.id()) || ShadowReads.test(R.id())) {
              MustClose = true;
              break;
            }
            // Close before any self-modifying instruction inside an open
            // shadow so OS restart at trigger_PC + 4 remains idempotent.
            for (const MachineOperand &UseMO : MI.operands()) {
              if (UseMO.isReg() && UseMO.readsReg() && UseMO.getReg() == R) {
                MustClose = true;
                break;
              }
            }
            if (MustClose)
              break;
          }
        }

        if (MustClose)
          closeShadow(I, MI.getDebugLoc(), Alpha::TRAPB);
      }

      if (isAlphaTrappingArithOpcode(Opc)) {
        PendingTrap = true;
        if (NeedsTrapShadow) {
          for (const MachineOperand &MO : MI.operands()) {
            if (!MO.isReg())
              continue;
            Register R = MO.getReg();
            if (!isTrackedReg(R))
              continue;
            if (MO.isDef())
              TrapDests.set(R.id());
            if (MO.readsReg())
              ShadowReads.set(R.id());
          }
        }
      } else if (PendingTrap && NeedsTrapShadow) {
        // Record reads of all non-trapping instructions inside the open shadow
        // so later instructions cannot overwrite their inputs (WAR).
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.readsReg())
            continue;
          Register R = MO.getReg();
          if (isTrackedReg(R))
            ShadowReads.set(R.id());
        }
      }
    }

    if (PendingTrap && NeedsTrapShadow)
      closeShadow(MBB.end(), DebugLoc(), Alpha::TRAPB);
  }

  return Changed;
}

namespace {

class AlphaTrapShadowLegacy : public MachineFunctionPass {
public:
  static char ID;
  AlphaTrapShadowLegacy() : MachineFunctionPass(ID) {
    initializeAlphaTrapShadowLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "Alpha IEEE FP Trap Shadow Barrier Pass";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runAlphaTrapShadow(MF);
  }
};

} // end anonymous namespace

char AlphaTrapShadowLegacy::ID = 0;

INITIALIZE_PASS(AlphaTrapShadowLegacy, DEBUG_TYPE,
                "Alpha IEEE FP Trap Shadow Barrier Pass", false, false)

FunctionPass *llvm::createAlphaTrapShadowPass() {
  return new AlphaTrapShadowLegacy();
}

PreservedAnalyses
AlphaTrapShadowPass::run(MachineFunction &MF,
                         MachineFunctionAnalysisManager &MFAM) {
  if (!runAlphaTrapShadow(MF))
    return PreservedAnalyses::all();
  return getMachineFunctionPassPreservedAnalyses().preserveSet<CFGAnalyses>();
}
