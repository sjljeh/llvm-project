//===-- AlphaTrapShadow.cpp - Alpha IEEE FP Trap Shadow / TRAPB Pass ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Enforces Alpha Architecture Reference Manual (4th Ed., 4.7.7.3) trap-shadow
// rules on pre-EV6 implementations (EV4/EV45/EV5/EV56/PCA56) that deliver
// imprecise arithmetic traps, or when strictfp is requested:
//   - Insert TRAPB before overwriting any source or destination register of
//     an active trapping (/s) FP instruction.
//   - Insert TRAPB before any branch, call, return, barrier, inline asm,
//     epilogue sequence, or basic-block fallthrough exit.
// On EV6+ CPUs with hardware precise traps (HasPreciseTrap), this pass is a
// no-op unless strictfp is explicitly active.
//
//===----------------------------------------------------------------------===//

#include "Alpha.h"
#include "AlphaSubtarget.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/IR/Function.h"

using namespace llvm;

#define DEBUG_TYPE "alpha-trap-shadow"

namespace {

class AlphaTrapShadow : public MachineFunctionPass {
public:
  static char ID;
  AlphaTrapShadow() : MachineFunctionPass(ID) {}

  StringRef getPassName() const override {
    return "Alpha IEEE FP Trap Shadow Barrier Pass";
  }

  bool runOnMachineFunction(MachineFunction &MF) override;

private:
  static bool isTrappingFPOp(unsigned Opc);
};

} // end anonymous namespace

char AlphaTrapShadow::ID = 0;

bool AlphaTrapShadow::isTrappingFPOp(unsigned Opc) {
  switch (Opc) {
  case Alpha::ADDS:
  case Alpha::SUBS:
  case Alpha::MULS:
  case Alpha::DIVS:
  case Alpha::SQRTS:
  case Alpha::ADDT:
  case Alpha::SUBT:
  case Alpha::MULT:
  case Alpha::DIVT:
  case Alpha::SQRTT:
  case Alpha::CMPTEQ:
  case Alpha::CMPTLT:
  case Alpha::CMPTLE:
  case Alpha::CMPTUN:
  case Alpha::CMPTEQs:
  case Alpha::CMPTLTs:
  case Alpha::CMPTLEs:
  case Alpha::CMPTUNs:
  case Alpha::CVTTQ:
  case Alpha::CVTST:
  case Alpha::CVTTS:
    return true;
  default:
    return false;
  }
}

bool AlphaTrapShadow::runOnMachineFunction(MachineFunction &MF) {
  const AlphaSubtarget &STI = MF.getSubtarget<AlphaSubtarget>();
  bool StrictFP = MF.getFunction().hasFnAttribute(Attribute::StrictFP);
  if (STI.hasPreciseTrap() && !StrictFP)
    return false;

  const TargetInstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo &TRI = *STI.getRegisterInfo();
  bool Changed = false;
  SmallBitVector ShadowRegs(TRI.getNumRegs());

  for (MachineBasicBlock &MBB : MF) {
    bool PendingTrap = false;
    ShadowRegs.reset();

    for (auto I = MBB.begin(), E = MBB.end(); I != E; ++I) {
      MachineInstr &MI = *I;
      if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition() ||
          MI.isImplicitDef() || MI.isKill())
        continue;

      unsigned Opc = MI.getOpcode();
      if (Opc == Alpha::TRAPB || Opc == Alpha::EXCB) {
        PendingTrap = false;
        ShadowRegs.reset();
        continue;
      }

      if (PendingTrap) {
        bool MustClose = MI.isBranch() || MI.isCall() || MI.isReturn() ||
                         MI.isTerminator() || MI.isInlineAsm() ||
                         MI.getFlag(MachineInstr::FrameDestroy) ||
                         Opc == Alpha::MB || Opc == Alpha::WMB ||
                         Opc == Alpha::CALL_PAL || Opc == Alpha::RDUNIQUE ||
                         Opc == Alpha::RDTEB || Opc == Alpha::GENTRAP;

        if (!MustClose) {
          for (const MachineOperand &MO : MI.operands()) {
            if (!MO.isReg() || !MO.isDef())
              continue;
            Register R = MO.getReg();
            if (R.isPhysical() && R.id() < ShadowRegs.size() &&
                ShadowRegs.test(R.id())) {
              MustClose = true;
              break;
            }
          }
        }

        if (MustClose) {
          BuildMI(MBB, I, MI.getDebugLoc(), TII.get(Alpha::TRAPB));
          Changed = true;
          PendingTrap = false;
          ShadowRegs.reset();
        }
      }

      if (isTrappingFPOp(Opc)) {
        PendingTrap = true;
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg())
            continue;
          Register R = MO.getReg();
          if (R.isPhysical() && R != Alpha::F31 && R != Alpha::R31 &&
              R.id() < ShadowRegs.size())
            ShadowRegs.set(R.id());
        }
      }
    }

    if (PendingTrap) {
      BuildMI(MBB, MBB.end(), DebugLoc(), TII.get(Alpha::TRAPB));
      Changed = true;
    }
  }

  return Changed;
}

FunctionPass *llvm::createAlphaTrapShadowPass() {
  return new AlphaTrapShadow();
}
