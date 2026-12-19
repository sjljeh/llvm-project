//===-- AlphaISelDAGToDAG.cpp - Alpha pattern matching inst selector ------===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
// This file defines a pattern matching instruction selector for Alpha,
// converting from a legalized dag to a Alpha dag.
//
//===----------------------------------------------------------------------===//

#include "Alpha.h"
#include "AlphaSubtarget.h"
#include "AlphaTargetMachine.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/SelectionDAGISel.h"
#include "llvm/Target/TargetOptions.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/GlobalValue.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <cstdlib>
#include <memory>

#define DEBUG_TYPE "alpha-isel"
#define PASS_NAME "Alpha DAG->DAG Pattern Instruction Selection"
using namespace llvm;

namespace {

  //===--------------------------------------------------------------------===//
  /// AlphaDAGToDAGISel - Alpha specific code to select Alpha machine
  /// instructions for SelectionDAG operations.
  class AlphaDAGToDAGISel : public SelectionDAGISel {
    const AlphaSubtarget *Subtarget = nullptr;
    static const int64_t IMM_LOW  = -32768;
    static const int64_t IMM_HIGH = 32767;
    static const int64_t IMM_MULT = 65536;
    static const int64_t IMM_FULLHIGH = IMM_HIGH + IMM_HIGH * IMM_MULT;
    static const int64_t IMM_FULLLOW = IMM_LOW + IMM_LOW  * IMM_MULT;

    static int64_t get_ldah16(int64_t x) {
      int64_t y = x / IMM_MULT;
      int64_t r = x % IMM_MULT;
      if (r > IMM_HIGH)
        ++y;
      else if (r < IMM_LOW)
        --y;
      return y;
    }

    static int64_t get_lda16(int64_t x) {
      return x - get_ldah16(x) * IMM_MULT;
    }

    /// get_zapImm - Return a zap mask if X is a valid immediate for a zapnot
    /// instruction (if not, return 0).  Note that this code accepts partial
    /// zap masks.  For example (and LHS, 1) is a valid zap, as long we know
    /// that the bits 1-7 of LHS are already zero.  If LHS is non-null, we are
    /// in checking mode.  If LHS is null, we assume that the mask has already
    /// been validated before.
    uint64_t get_zapImm(SDValue LHS, uint64_t Constant) const {
      uint64_t BitsToCheck = 0;
      unsigned Result = 0;
      for (unsigned i = 0; i != 8; ++i) {
        if (((Constant >> 8*i) & 0xFF) == 0) {
          // nothing to do.
        } else {
          Result |= 1 << i;
          if (((Constant >> 8*i) & 0xFF) == 0xFF) {
            // If the entire byte is set, zapnot the byte.
          } else if (LHS.getNode() == 0) {
            // Otherwise, if the mask was previously validated, we know its okay
            // to zapnot this entire byte even though all the bits aren't set.
          } else {
            // Otherwise we don't know that the it's okay to zapnot this entire
            // byte.  Only do this iff we can prove that the missing bits are
            // already null, so the bytezap doesn't need to really null them.
            BitsToCheck |= ~Constant & (0xFFULL << 8*i);
          }
        }
      }

      // If there are missing bits in a byte (for example, X & 0xEF00), check to
      // see if the missing bits (0x1000) are already known zero if not, the zap
      // isn't okay to do, as it won't clear all the required bits.
      if (BitsToCheck &&
          !CurDAG->MaskedValueIsZero(LHS,
                                     APInt(LHS.getValueSizeInBits(),
                                           BitsToCheck)))
        return 0;

      return Result;
    }

    static uint64_t get_zapImm(uint64_t x) {
      unsigned build = 0;
      for(int i = 0; i != 8; ++i) {
        if ((x & 0x00FF) == 0x00FF)
          build |= 1 << i;
        else if ((x & 0x00FF) != 0)
          return 0;
        x >>= 8;
      }
      return build;
    }


    static uint64_t getNearPower2(uint64_t x) {
      if (!x) return 0;
      unsigned at = countl_zero(x);
      uint64_t complow = 1ULL << (63 - at);
      if (at == 0)
        return complow;
      uint64_t comphigh = complow << 1;
      if (x - complow <= comphigh - x)
        return complow;
      else
        return comphigh;
    }

    static bool chkRemNearPower2(uint64_t x, uint64_t r, bool swap) {
      uint64_t y = getNearPower2(x);
      if (swap)
        return y > x && (y - x) == r;
      else
        return x > y && (x - y) == r;
    }

    static uint64_t abs64(int64_t x) { return x < 0 ? -uint64_t(x) : x; }

  public:
    AlphaDAGToDAGISel() = delete;

    explicit AlphaDAGToDAGISel(AlphaTargetMachine &TM, CodeGenOptLevel OptLevel)
        : SelectionDAGISel(TM, OptLevel) {}

    bool runOnMachineFunction(MachineFunction &MF) override {
      Subtarget = &MF.getSubtarget<AlphaSubtarget>();
      bool Result = SelectionDAGISel::runOnMachineFunction(MF);
      // Alpha ARM section 4.7.7.3: for any instruction marked for software
      // exception completion (/s) or trapping integer overflow (/v), the
      // destination register must never alias a source register (Fc != Fa &&
      // Fc != Fb) on any Alpha generation (including EV6/EV67) so the OS
      // completion handler can read intact input operands after a trap.
      for (MachineBasicBlock &MBB : MF) {
        for (MachineInstr &MI : MBB) {
          if (isAlphaTrappingArithOpcode(MI.getOpcode()) &&
              MI.getNumOperands() > 0 && MI.getOperand(0).isReg() &&
              MI.getOperand(0).isDef())
            MI.getOperand(0).setIsEarlyClobber(true);
        }
      }
      return Result;
    }

    /// getI64Imm - Return a target constant with the specified value, of type
    /// i64.
    inline SDValue getI64Imm(int64_t Imm) {
      return CurDAG->getTargetConstant(Imm, SDLoc(), MVT::i64);
    }

    void PreprocessISelDAG() override;

    // Select - Convert the specified operand from a target-independent to a
    // target-specific node if it hasn't already been changed.
    void Select(SDNode *N) override;

    /// SelectInlineAsmMemoryOperand - Implement addressing mode selection for
    /// inline asm expressions.
    bool SelectInlineAsmMemoryOperand(
        const SDValue &Op, InlineAsm::ConstraintCode ConstraintCode,
        std::vector<SDValue> &OutOps) override {
      SDValue Op0;
      switch (ConstraintCode) {
      default: return true;
      case InlineAsm::ConstraintCode::m:   // memory
        Op0 = Op;
        break;
      }

      OutOps.push_back(Op0);
      return false;
    }

// Include the pieces autogenerated from the target description.
#include "AlphaGenDAGISel.inc"

private:
    /// getTargetMachine - Return a reference to the TargetMachine, casted
    /// to the target-specific type.
    const AlphaTargetMachine &getTargetMachine() {
      return static_cast<const AlphaTargetMachine &>(TM);
    }

    /// getInstrInfo - Return a reference to the TargetInstrInfo, casted
    /// to the target-specific type.
    const AlphaInstrInfo *getInstrInfo() {
      return static_cast<const AlphaInstrInfo *>(MF->getSubtarget().getInstrInfo());
    }

    SDNode *getGlobalBaseReg();
    SDNode *getGlobalRetAddr();
    void SelectCALL(SDNode *Op);

  };

  class AlphaDAGToDAGISelLegacy : public SelectionDAGISelLegacy {
  public:
    static char ID;
    explicit AlphaDAGToDAGISelLegacy(AlphaTargetMachine &TM,
                                     CodeGenOptLevel OptLevel)
        : SelectionDAGISelLegacy(
              ID, std::make_unique<AlphaDAGToDAGISel>(TM, OptLevel)) {
      initializeAlphaDAGToDAGISelLegacyPass(*PassRegistry::getPassRegistry());
    }

    StringRef getPassName() const override { return PASS_NAME; }
  };
} // end anonymous namespace

char AlphaDAGToDAGISelLegacy::ID = 0;

INITIALIZE_PASS(AlphaDAGToDAGISelLegacy, DEBUG_TYPE, PASS_NAME, false, false)

/// getGlobalBaseReg - Output the instructions required to put the
/// GOT address into a register.
///
SDNode *AlphaDAGToDAGISel::getGlobalBaseReg() {
  unsigned GlobalBaseReg = getInstrInfo()->getGlobalBaseReg(MF);
  return CurDAG->getRegister(GlobalBaseReg, MVT::i64).getNode();
}

/// getGlobalRetAddr - Grab the return address.
///
SDNode *AlphaDAGToDAGISel::getGlobalRetAddr() {
  unsigned GlobalRetAddr = getInstrInfo()->getGlobalRetAddr(MF);
  return CurDAG->getRegister(GlobalRetAddr, MVT::i64).getNode();
}

/// On Windows NT Alpha32, 32-bit virtual addresses (including 0x80000000..
/// 0xFFFFFFFF) must be canonically sign-extended in 64-bit GPRs before any
/// memory operation or indirect branch/call. Enforce that invariant once at
/// the ISel boundary so TableGen folds (sext_inreg (add/sub ...), i32) into
/// single-cycle addl/subl/s4addl/s8addl while leaving already-canonical bases
/// (ldl, ldah+lda, FrameIndex, AssertSext args) and __ptr64 (AS 272) untouched.
static SDValue canonicalizeAlpha32Addr(SDValue Addr, SelectionDAG &DAG) {
  if (Addr.getValueType() != MVT::i64)
    return Addr;
  switch (Addr.getOpcode()) {
  case ISD::FrameIndex:
  case AlphaISD::GPRelLo:
  case AlphaISD::SecRelLo:
  case AlphaISD::RDTEB:
    return Addr;
  default:
    break;
  }
  if (DAG.ComputeNumSignBits(Addr) >= 33)
    return Addr;

  // On Alpha, 32-bit loads (EXTLOAD/SEXTLOAD of i32) always select to `ldl`,
  // which hardware-sign-extends bit 31 into bits 63..32.
  if (auto *LD = dyn_cast<LoadSDNode>(Addr);
      LD && LD->getMemoryVT() == MVT::i32 &&
      LD->getExtensionType() != ISD::ZEXTLOAD)
    return Addr;

  // Cross-block virtual registers already defined by a canonical 32-bit
  // sign-extending instruction or ABI argument live-in need no redundant addl.
  if (Addr.getOpcode() == ISD::CopyFromReg) {
    Register Reg = cast<RegisterSDNode>(Addr.getOperand(1))->getReg();
    const MachineRegisterInfo &MRI = DAG.getMachineFunction().getRegInfo();
    const MachineFunction &MF = DAG.getMachineFunction();
    const Function &F = MF.getFunction();
    auto isCanonicalPhysReg = [&](Register PReg) {
      if (!PReg.isPhysical())
        return false;
      if (PReg == Alpha::R15 || PReg == Alpha::R30)
        return true;
      // An incoming integer argument register $16..$21 is guaranteed canonical
      // 32-bit sign-extended only if the corresponding IR parameter is i32 or
      // a default/signed 32-bit pointer (never i64, i8/i16 zext, or __uptr).
      if (PReg >= Alpha::R16 && PReg <= Alpha::R21) {
        unsigned Idx = PReg.id() - Alpha::R16;
        if (Idx < F.arg_size()) {
          const Type *Ty = F.getArg(Idx)->getType();
          if (Ty->isIntegerTy(32))
            return true;
          if (const auto *PT = dyn_cast<PointerType>(Ty);
              PT && PT->getAddressSpace() != 271 &&
              PT->getAddressSpace() != 272)
            return true;
        }
      }
      return false;
    };
    if (isCanonicalPhysReg(Reg))
      return Addr;
    for (unsigned Depth = 0; Depth < 8 && Reg.isVirtual(); ++Depth) {
      for (const auto &[LivePhys, LiveVirt] : MRI.liveins()) {
        if (LiveVirt == Reg && isCanonicalPhysReg(LivePhys))
          return Addr;
      }
      const MachineInstr *Def = MRI.getUniqueVRegDef(Reg);
      if (!Def)
        break;
      if (Def->isCopy()) {
        Register Src = Def->getOperand(1).getReg();
        if (isCanonicalPhysReg(Src))
          return Addr;
        Reg = Src;
        continue;
      }
      switch (Def->getOpcode()) {
      case Alpha::LDL:
      case Alpha::LDLr:
      case Alpha::ADDLr:
      case Alpha::ADDLi:
      case Alpha::SUBLr:
      case Alpha::SUBLi:
      case Alpha::S4ADDLr:
      case Alpha::S4ADDLi:
      case Alpha::S8ADDLr:
      case Alpha::S8ADDLi:
      case Alpha::S4SUBLr:
      case Alpha::S4SUBLi:
      case Alpha::S8SUBLr:
      case Alpha::S8SUBLi:
      case Alpha::LDAr:
      case Alpha::LDAsr:
        return Addr;
      default:
        break;
      }
      break;
    }
  }

  SDLoc DL(Addr);
  if (auto *CN = dyn_cast<ConstantSDNode>(Addr)) {
    uint64_t Val = CN->getZExtValue();
    return DAG.getConstant(SignExtend64<32>(Val), DL, MVT::i64);
  }
  // Keep Base + signed-16-bit displacement foldable into memory instructions
  // while ensuring Base itself is canonically sign-extended.
  if (Addr.getOpcode() == ISD::ADD) {
    if (auto *CN = dyn_cast<ConstantSDNode>(Addr.getOperand(1))) {
      int64_t Off = CN->getSExtValue();
      if (isInt<16>(Off)) {
        SDValue Base = canonicalizeAlpha32Addr(Addr.getOperand(0), DAG);
        if (Base != Addr.getOperand(0))
          return DAG.getNode(ISD::ADD, DL, MVT::i64, Base, Addr.getOperand(1));
        return Addr;
      }
    }
  }
  // Strip redundant zero-extension or 32-bit mask before sign-extending so
  // inttoptr(zext i32) lowers to a single addl without a dead zapnot.
  SDValue Inner = Addr;
  if (Inner.getOpcode() == ISD::AND) {
    if (auto *MaskC = dyn_cast<ConstantSDNode>(Inner.getOperand(1));
        MaskC && MaskC->getZExtValue() == 0xFFFFFFFFULL)
      Inner = Inner.getOperand(0);
  }
  if (DAG.ComputeNumSignBits(Inner) >= 33)
    return Inner;
  return DAG.getNode(ISD::SIGN_EXTEND_INREG, DL, MVT::i64, Inner,
                     DAG.getValueType(MVT::i32));
}

void AlphaDAGToDAGISel::PreprocessISelDAG() {
  if (!Subtarget->isAlpha32())
    return;

  bool Changed = false;
  SmallVector<SDNode *, 32> Worklist;
  for (SDNode &N : CurDAG->allnodes())
    Worklist.push_back(&N);

  for (SDNode *N : Worklist) {
    if (N->use_empty() && N->getOpcode() != ISD::STORE &&
        N->getOpcode() != ISD::PREFETCH && N->getOpcode() != ISD::BRIND &&
        N->getOpcode() != AlphaISD::CALL &&
        N->getOpcode() != AlphaISD::TC_RETURN &&
        N->getOpcode() != AlphaISD::STQ_U &&
        N->getOpcode() != AlphaISD::STB_RMW &&
        N->getOpcode() != AlphaISD::STW_RMW &&
        N->getOpcode() != AlphaISD::STW_U_RMW && !isa<MemSDNode>(N))
      continue;

    int PtrOpIdx = -1;
    if (auto *Mem = dyn_cast<MemSDNode>(N)) {
      if (Mem->getAddressSpace() == 271 || // __ptr32 __uptr
          Mem->getAddressSpace() == 272)   // __ptr64
        continue;
      if (N->getOpcode() == ISD::ATOMIC_STORE || isa<StoreSDNode>(N))
        PtrOpIdx = 2;
      else if (isa<LoadSDNode>(N) || isa<AtomicSDNode>(N) ||
               N->getOpcode() == ISD::PREFETCH)
        PtrOpIdx = 1;
    } else if (N->getOpcode() == AlphaISD::LDQ_U) {
      PtrOpIdx = 1;
    } else if (N->getOpcode() == AlphaISD::STQ_U ||
               N->getOpcode() == AlphaISD::STB_RMW ||
               N->getOpcode() == AlphaISD::STW_RMW ||
               N->getOpcode() == AlphaISD::STW_U_RMW) {
      PtrOpIdx = 2;
    } else if (N->getOpcode() == ISD::BRIND) {
      PtrOpIdx = 1;
    } else if (N->getOpcode() == AlphaISD::CALL ||
               N->getOpcode() == AlphaISD::TC_RETURN) {
      SDValue Callee = N->getOperand(1);
      if (Callee.getOpcode() != ISD::TargetGlobalAddress &&
          Callee.getOpcode() != ISD::TargetExternalSymbol)
        PtrOpIdx = 1;
    }

    if (PtrOpIdx < 0 || static_cast<unsigned>(PtrOpIdx) >= N->getNumOperands())
      continue;
    SDValue OrigPtr = N->getOperand(PtrOpIdx);
    SDValue CanonPtr = canonicalizeAlpha32Addr(OrigPtr, *CurDAG);
    if (CanonPtr != OrigPtr) {
      SmallVector<SDValue, 8> Ops(N->op_begin(), N->op_end());
      Ops[PtrOpIdx] = CanonPtr;
      SDNode *NewN = CurDAG->UpdateNodeOperands(N, Ops);
      if (NewN != N)
        CurDAG->ReplaceAllUsesWith(N, NewN);
      Changed = true;
    }
  }

  // Prune pre-canonicalization address nodes left dead by UpdateNodeOperands /
  // ReplaceAllUsesWith; otherwise stale uses remain in allnodes() and break
  // ScheduleDAGLinearize's N->use_size() degree counting.
  if (Changed)
    CurDAG->RemoveDeadNodes();
}

// Select - Convert the specified operand from a target-independent to a
// target-specific node if it hasn't already been changed.
void AlphaDAGToDAGISel::Select(SDNode *N) {
  if (N->isMachineOpcode())
    return;   // Already selected.
  SDLoc dl(N);

  switch (N->getOpcode()) {
  default: break;
  case AlphaISD::CALL:
    SelectCALL(N);
    return;

  case AlphaISD::TC_RETURN: {
    // CHAIN = TC_RETURN CHAIN, CALLEE, REGS... [, INFLAG]
    SDValue Chain = N->getOperand(0);
    SDValue Callee = N->getOperand(1);
    SDValue InFlag;
    unsigned NumOps = N->getNumOperands();
    if (N->getOperand(NumOps - 1).getValueType() == MVT::Glue) {
      InFlag = N->getOperand(NumOps - 1);
      --NumOps;
    }
    bool IsDirect =
        (Callee.getOpcode() == ISD::TargetGlobalAddress ||
         Callee.getOpcode() == ISD::TargetExternalSymbol) &&
        getTargetMachine().getTargetTriple().isOSBinFormatCOFF();
    SmallVector<SDValue, 16> Ops;
    if (IsDirect) {
      Ops.push_back(Callee);
      for (unsigned I = 2; I != NumOps; ++I)
        Ops.push_back(N->getOperand(I));
      Ops.push_back(Chain);
      if (InFlag)
        Ops.push_back(InFlag);
      CurDAG->SelectNodeTo(N, Alpha::TCRETURNdi, MVT::Other, Ops);
      return;
    }
    Chain = CurDAG->getCopyToReg(Chain, dl, Alpha::R27, Callee, InFlag);
    InFlag = Chain.getValue(1);
    for (unsigned I = 2; I != NumOps; ++I)
      Ops.push_back(N->getOperand(I));
    Ops.push_back(Chain);
    Ops.push_back(InFlag);
    CurDAG->SelectNodeTo(N, Alpha::TCRETURNri, MVT::Other, Ops);
    return;
  }

  case ISD::FrameIndex: {
    int FI = cast<FrameIndexSDNode>(N)->getIndex();
    CurDAG->SelectNodeTo(N, Alpha::LDA, MVT::i64,
                         CurDAG->getTargetFrameIndex(FI, MVT::i32),
                         CurDAG->getRegister(Alpha::R31, MVT::i64));
    return;
  }
  case ISD::GLOBAL_OFFSET_TABLE:
    ReplaceNode(N, getGlobalBaseReg());
    return;
  case AlphaISD::GlobalRetAddr:
    ReplaceNode(N, getGlobalRetAddr());
    return;

  case AlphaISD::DivCall: {
    SDValue Chain = CurDAG->getEntryNode();
    SDValue N0 = N->getOperand(0);
    SDValue N1 = N->getOperand(1);
    SDValue N2 = N->getOperand(2);

    if (getTargetMachine().getTargetTriple().isOSBinFormatCOFF()) {
      Chain = CurDAG->getCopyToReg(Chain, dl, Alpha::R16, N1, SDValue(0, 0));
      Chain = CurDAG->getCopyToReg(Chain, dl, Alpha::R17, N2,
                                   Chain.getValue(1));
      Chain = CurDAG->getCopyToReg(Chain, dl, Alpha::R27, N0,
                                   Chain.getValue(1));
      const TargetRegisterInfo *TRI = Subtarget->getRegisterInfo();
      SDValue RegMask =
          CurDAG->getRegisterMask(TRI->getCallPreservedMask(*MF, CallingConv::C));
      SDValue CallOps[] = {
          CurDAG->getRegister(Alpha::R16, MVT::i64),
          CurDAG->getRegister(Alpha::R17, MVT::i64),
          CurDAG->getRegister(Alpha::R27, MVT::i64),
          RegMask,
          Chain,
          Chain.getValue(1),
      };
      SDNode *CNode = CurDAG->getMachineNode(
          Alpha::JSR, dl, MVT::Other, MVT::Glue, CallOps);
      Chain = CurDAG->getCopyFromReg(SDValue(CNode, 0), dl, Alpha::R0,
                                     MVT::i64, SDValue(CNode, 1));
      CurDAG->SelectNodeTo(N, Alpha::BISr, MVT::i64, Chain, Chain);
      return;
    }

    Chain = CurDAG->getCopyToReg(Chain, dl, Alpha::R24, N1,
                                 SDValue(0,0));
    Chain = CurDAG->getCopyToReg(Chain, dl, Alpha::R25, N2,
                                 Chain.getValue(1));
    Chain = CurDAG->getCopyToReg(Chain, dl, Alpha::R27, N0,
                                 Chain.getValue(1));
    SDNode *CNode =
      CurDAG->getMachineNode(Alpha::JSRs, dl, MVT::Other, MVT::Glue,
                             Chain, Chain.getValue(1));
    Chain = CurDAG->getCopyFromReg(SDValue(CNode, 0), dl, Alpha::R27, MVT::i64,
                                   SDValue(CNode, 1));
    CurDAG->SelectNodeTo(N, Alpha::BISr, MVT::i64, Chain, Chain);
    return;
  }

  case ISD::READCYCLECOUNTER: {
    SDValue Chain = N->getOperand(0);
    ReplaceNode(N, CurDAG->getMachineNode(Alpha::RPCC, dl, MVT::i64,
                                          MVT::Other, Chain));
    return;
  }

  case ISD::ATOMIC_LOAD_MIN:
  case ISD::ATOMIC_LOAD_MAX:
  case ISD::ATOMIC_LOAD_UMIN:
  case ISD::ATOMIC_LOAD_UMAX: {
    auto *AN = cast<AtomicSDNode>(N);
    bool Is32 = AN->getMemoryVT() == MVT::i32;
    SDValue Chain = N->getOperand(0);
    SDValue Ptr = N->getOperand(1);
    SDValue Val = N->getOperand(2);
    if (Is32) {
      // ldl_l sign-extends 32-bit loads to 64 bits; sign-extending Val makes
      // both signed (cmplt) and unsigned (cmpult) 64-bit comparisons exact for
      // all 32-bit values.
      Val = SDValue(CurDAG->getMachineNode(Alpha::ADDLi, dl, MVT::i64, Val,
                                           getI64Imm(0)),
                    0);
    }
    unsigned Opc = 0;
    switch (N->getOpcode()) {
    case ISD::ATOMIC_LOAD_MIN:
      Opc = Is32 ? Alpha::ATOMIC_MIN32 : Alpha::ATOMIC_MIN64;
      break;
    case ISD::ATOMIC_LOAD_MAX:
      Opc = Is32 ? Alpha::ATOMIC_MAX32 : Alpha::ATOMIC_MAX64;
      break;
    case ISD::ATOMIC_LOAD_UMIN:
      Opc = Is32 ? Alpha::ATOMIC_UMIN32 : Alpha::ATOMIC_UMIN64;
      break;
    case ISD::ATOMIC_LOAD_UMAX:
      Opc = Is32 ? Alpha::ATOMIC_UMAX32 : Alpha::ATOMIC_UMAX64;
      break;
    default:
      llvm_unreachable("Unexpected atomic min/max opcode");
    }
    SDValue Ops[] = {Ptr, Val, Chain};
    SDNode *Res = CurDAG->getMachineNode(
        Opc, dl, CurDAG->getVTList(MVT::i64, MVT::i64, MVT::Other), Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Res), {AN->getMemOperand()});
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    ReplaceUses(SDValue(N, 1), SDValue(Res, 2));
    CurDAG->RemoveDeadNode(N);
    return;
  }

  case AlphaISD::STB_RMW:
  case AlphaISD::STW_RMW: {
    SDValue Chain = N->getOperand(0);
    SDValue Val = N->getOperand(1);
    SDValue Ptr = N->getOperand(2);
    unsigned Opc = (N->getOpcode() == AlphaISD::STB_RMW) ? Alpha::STB_RMW
                                                         : Alpha::STW_RMW;
    SDValue Ops[] = {Val, Ptr, Chain};
    SDNode *Res = CurDAG->getMachineNode(
        Opc, dl, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 1));
    CurDAG->RemoveDeadNode(N);
    return;
  }

  case AlphaISD::STW_U_RMW: {
    SDValue Chain = N->getOperand(0);
    SDValue Val = N->getOperand(1);
    SDValue Ptr = N->getOperand(2);
    SDValue Ops[] = {Val, Ptr, Chain};
    SDNode *Res = CurDAG->getMachineNode(
        Alpha::STW_U_RMW, dl,
        CurDAG->getVTList(MVT::i64, MVT::i64, MVT::Other), Ops);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 2));
    CurDAG->RemoveDeadNode(N);
    return;
  }

  case ISD::PREFETCH: {
    SDValue Chain = N->getOperand(0);
    SDValue Addr = N->getOperand(1);
    uint64_t RW = cast<ConstantSDNode>(N->getOperand(2))->getZExtValue();
    uint64_t Locality = cast<ConstantSDNode>(N->getOperand(3))->getZExtValue();
    uint64_t CacheType = cast<ConstantSDNode>(N->getOperand(4))->getZExtValue();
    if (CacheType == 0) {
      ReplaceUses(SDValue(N, 0), Chain);
      CurDAG->RemoveDeadNode(N);
      return;
    }
    int64_t Disp = 0;
    SDValue Base = Addr;
    if (Addr.getOpcode() == ISD::ADD) {
      if (auto *C = dyn_cast<ConstantSDNode>(Addr.getOperand(1))) {
        int64_t Off = C->getSExtValue();
        if (isInt<16>(Off)) {
          Base = Addr.getOperand(0);
          Disp = Off;
        }
      }
    }
    unsigned Opc = Alpha::PREFETCH;
    if (RW == 0)
      Opc = (Locality == 0) ? Alpha::PREFETCH_EN : Alpha::PREFETCH;
    else
      Opc = (Locality == 0 && Subtarget->hasEV7PrefetchEN())
                ? Alpha::PREFETCH_MEN
                : Alpha::PREFETCH_M;
    CurDAG->SelectNodeTo(N, Opc, MVT::Other, getI64Imm(Disp), Base, Chain);
    return;
  }

  case ISD::Constant: {
    uint64_t uval = cast<ConstantSDNode>(N)->getZExtValue();

    if (uval == 0) {
      SDValue Result = CurDAG->getCopyFromReg(CurDAG->getEntryNode(), dl,
                                                Alpha::R31, MVT::i64);
      ReplaceUses(SDValue(N, 0), Result);
      return;
    }

    int64_t val = (int64_t)uval;
    int32_t val32 = (int32_t)val;
    if (val <= IMM_HIGH + IMM_HIGH * IMM_MULT &&
        val >= IMM_LOW  + IMM_LOW  * IMM_MULT)
      break; //(LDAH (LDA))
    if ((uval >> 31) == 0 && //empty upper bits after signed 32-bit materialize
        val32 <= IMM_HIGH + IMM_HIGH * IMM_MULT)
      // val32 >= IMM_LOW  + IMM_LOW  * IMM_MULT) //always true
      break; //(zext (LDAH (LDA)))
    // A zero-extended 32-bit value with bit 31 set, such as a promoted i32
    // -1: materialize it sign-extended and clear the upper half. The constant
    // pool below is addressed from $gp, which Windows NT does not set up.
    if ((uval >> 32) == 0) {
      SDValue Reg = CurDAG->getRegister(Alpha::R31, MVT::i64);
      // For uval in [0x7FFF8000, 0x7FFFFFFF], get_ldah16(val32) returns +32768
      // which overflows int16_t. Wrap to -32768 (int16_t): the low 32 bits of
      // ((-32768LL << 16) + Lo) equal uval and ZAPNOTi 15 clears bits 63:32.
      int64_t Hi = static_cast<int16_t>(get_ldah16(val32));
      int64_t Lo = get_lda16(val32);
      if (Hi) {
        SDNode *LDAH = CurDAG->getMachineNode(Alpha::LDAH, dl, MVT::i64,
                                              getI64Imm(Hi), Reg);
        Reg = SDValue(LDAH, 0);
      }
      SDNode *LDA =
          CurDAG->getMachineNode(Alpha::LDA, dl, MVT::i64, getI64Imm(Lo), Reg);
      CurDAG->SelectNodeTo(N, Alpha::ZAPNOTi, MVT::i64, SDValue(LDA, 0),
                           getI64Imm(15));
      return;
    }
    // 64-bit constant ALU synthesis (avoids .rdata constant-pool loads).
    if (uint64_t ZMask = get_zapImm(uval)) {
      SDNode *AllOnes = CurDAG->getMachineNode(
          Alpha::LDA, dl, MVT::i64, getI64Imm(-1),
          CurDAG->getRegister(Alpha::R31, MVT::i64));
      CurDAG->SelectNodeTo(N, Alpha::ZAPNOTi, MVT::i64, SDValue(AllOnes, 0),
                           getI64Imm(ZMask));
      return;
    }
    // Leading-zero bitmasks (1ULL << N) - 1 (e.g. INT64_MAX = 0x7FFF...FFFF):
    // synthesize as `lda -1($31)` + `srl (64 - N)` (2 insns, 0 memory loads).
    if (isMask_64(uval)) {
      unsigned Shift = llvm::countl_zero(uval);
      if (Shift > 0 && Shift < 64) {
        SDNode *AllOnes = CurDAG->getMachineNode(
            Alpha::LDA, dl, MVT::i64, getI64Imm(-1),
            CurDAG->getRegister(Alpha::R31, MVT::i64));
        CurDAG->SelectNodeTo(N, Alpha::SRLi, MVT::i64, SDValue(AllOnes, 0),
                             getI64Imm(Shift));
        return;
      }
    }
    {
      unsigned TZ = llvm::countr_zero(uval);
      if (TZ > 0 && TZ < 64) {
        int64_t SShifted = static_cast<int64_t>(uval) >> TZ;
        uint64_t UShifted = uval >> TZ;
        if (UShifted <= static_cast<uint64_t>(IMM_HIGH)) {
          SDNode *Base = CurDAG->getMachineNode(
              Alpha::LDA, dl, MVT::i64, getI64Imm(static_cast<int64_t>(UShifted)),
              CurDAG->getRegister(Alpha::R31, MVT::i64));
          CurDAG->SelectNodeTo(N, Alpha::SLi, MVT::i64, SDValue(Base, 0),
                               getI64Imm(TZ));
          return;
        }
        if ((static_cast<uint64_t>(SShifted) << TZ) == uval &&
            SShifted <= IMM_FULLHIGH && SShifted >= IMM_FULLLOW) {
          SDValue Base;
          if (isInt<16>(SShifted)) {
            Base = SDValue(
                CurDAG->getMachineNode(
                    Alpha::LDA, dl, MVT::i64, getI64Imm(SShifted),
                    CurDAG->getRegister(Alpha::R31, MVT::i64)),
                0);
          } else {
            SDNode *Hi = CurDAG->getMachineNode(
                Alpha::LDAH, dl, MVT::i64, getI64Imm(get_ldah16(SShifted)),
                CurDAG->getRegister(Alpha::R31, MVT::i64));
            Base = SDValue(
                CurDAG->getMachineNode(Alpha::LDA, dl, MVT::i64,
                                       getI64Imm(get_lda16(SShifted)),
                                       SDValue(Hi, 0)),
                0);
          }
          CurDAG->SelectNodeTo(N, Alpha::SLi, MVT::i64, Base, getI64Imm(TZ));
          return;
        }
      }
    }
    // Else use the constant pool
    ConstantInt *C = ConstantInt::get(
                                Type::getInt64Ty(*CurDAG->getContext()), uval);
    SDValue CPI = CurDAG->getTargetConstantPool(C, MVT::i64);
    if (getTargetMachine().getTargetTriple().isOSBinFormatCOFF()) {
      if (Subtarget->isAlpha32()) {
        SDNode *Hi = CurDAG->getMachineNode(
            Alpha::LDAHr, dl, MVT::i64, CPI,
            CurDAG->getRegister(Alpha::R31, MVT::i64));
        SDValue Ops[] = {CPI, SDValue(Hi, 0), CurDAG->getEntryNode()};
        CurDAG->SelectNodeTo(N, Alpha::LDQr,
                             CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
        return;
      }
      SDNode *Q3 = CurDAG->getMachineNode(
          Alpha::LDAq3, dl, MVT::i64, CPI,
          CurDAG->getRegister(Alpha::R31, MVT::i64));
      SDNode *Sh = CurDAG->getMachineNode(Alpha::SLi, dl, MVT::i64,
                                          SDValue(Q3, 0), getI64Imm(32));
      SDNode *Q2 = CurDAG->getMachineNode(Alpha::LDAHq2, dl, MVT::i64, CPI,
                                          SDValue(Sh, 0));
      SDValue Ops[] = {CPI, SDValue(Q2, 0), CurDAG->getEntryNode()};
      CurDAG->SelectNodeTo(N, Alpha::LDQq1,
                           CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
      return;
    }
    SDNode *Tmp = CurDAG->getMachineNode(Alpha::LDAHr, dl, MVT::i64, CPI,
                                         SDValue(getGlobalBaseReg(), 0));
    SDValue Ops[] = {CPI, SDValue(Tmp, 0), CurDAG->getEntryNode()};
    CurDAG->SelectNodeTo(N, Alpha::LDQr,
                         CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    return;
  }
  case ISD::TargetConstantFP:
  case ISD::ConstantFP: {
    ConstantFPSDNode *CN = cast<ConstantFPSDNode>(N);
    bool isDouble = N->getValueType(0) == MVT::f64;
    EVT T = isDouble ? MVT::f64 : MVT::f32;
    if (CN->getValueAPF().isPosZero()) {
      CurDAG->SelectNodeTo(N, isDouble ? Alpha::CPYST : Alpha::CPYSS,
                           T, CurDAG->getRegister(Alpha::F31, T),
                           CurDAG->getRegister(Alpha::F31, T));
      return;
    } else if (CN->getValueAPF().isNegZero()) {
      CurDAG->SelectNodeTo(N, isDouble ? Alpha::CPYSNT : Alpha::CPYSNS,
                           T, CurDAG->getRegister(Alpha::F31, T),
                           CurDAG->getRegister(Alpha::F31, T));
      return;
    } else {
      report_fatal_error("Unhandled FP constant type");
    }
    break;
  }

  case ISD::SETCC:
    if (N->getOperand(0).getNode()->getValueType(0).isFloatingPoint()) {
      ISD::CondCode CC = cast<CondCodeSDNode>(N->getOperand(2))->get();
      SDValue LHS = N->getOperand(0);
      SDValue RHS = N->getOperand(1);
      bool IsF32 = LHS.getValueType() == MVT::f32;
      unsigned CmpEqOpc = IsF32 ? Alpha::CMPTEQs : Alpha::CMPTEQ;
      unsigned CmpLtOpc = IsF32 ? Alpha::CMPTLTs : Alpha::CMPTLT;
      unsigned CmpLeOpc = IsF32 ? Alpha::CMPTLEs : Alpha::CMPTLE;
      unsigned CmpUnOpc = IsF32 ? Alpha::CMPTUNs : Alpha::CMPTUN;
      SDNode *cmp = nullptr;

      switch (CC) {
      default:
        LLVM_DEBUG(N->dump(CurDAG));
        llvm_unreachable("Unknown FP comparison!");
      case ISD::SETEQ:
      case ISD::SETOEQ:
        cmp = CurDAG->getMachineNode(CmpEqOpc, dl, MVT::f64, LHS, RHS);
        break;
      case ISD::SETUEQ: {
        SDNode *Eq =
            CurDAG->getMachineNode(CmpEqOpc, dl, MVT::f64, LHS, RHS);
        SDNode *Un =
            CurDAG->getMachineNode(CmpUnOpc, dl, MVT::f64, LHS, RHS);
        cmp = CurDAG->getMachineNode(Alpha::ADDT, dl, MVT::f64, SDValue(Eq, 0),
                                     SDValue(Un, 0));
        break;
      }
      case ISD::SETLT:
      case ISD::SETOLT:
        cmp = CurDAG->getMachineNode(CmpLtOpc, dl, MVT::f64, LHS, RHS);
        break;
      case ISD::SETULT: {
        // !(RHS <= LHS) == (LHS < RHS) || unordered
        SDNode *Ge =
            CurDAG->getMachineNode(CmpLeOpc, dl, MVT::f64, RHS, LHS);
        cmp = CurDAG->getMachineNode(Alpha::CMPTEQ, dl, MVT::f64,
                                     SDValue(Ge, 0),
                                     CurDAG->getRegister(Alpha::F31, MVT::f64));
        break;
      }
      case ISD::SETLE:
      case ISD::SETOLE:
        cmp = CurDAG->getMachineNode(CmpLeOpc, dl, MVT::f64, LHS, RHS);
        break;
      case ISD::SETULE: {
        // !(RHS < LHS) == (LHS <= RHS) || unordered
        SDNode *Gt =
            CurDAG->getMachineNode(CmpLtOpc, dl, MVT::f64, RHS, LHS);
        cmp = CurDAG->getMachineNode(Alpha::CMPTEQ, dl, MVT::f64,
                                     SDValue(Gt, 0),
                                     CurDAG->getRegister(Alpha::F31, MVT::f64));
        break;
      }
      case ISD::SETGT:
      case ISD::SETOGT:
        cmp = CurDAG->getMachineNode(CmpLtOpc, dl, MVT::f64, RHS, LHS);
        break;
      case ISD::SETUGT: {
        // !(LHS <= RHS) == (LHS > RHS) || unordered
        SDNode *Le =
            CurDAG->getMachineNode(CmpLeOpc, dl, MVT::f64, LHS, RHS);
        cmp = CurDAG->getMachineNode(Alpha::CMPTEQ, dl, MVT::f64,
                                     SDValue(Le, 0),
                                     CurDAG->getRegister(Alpha::F31, MVT::f64));
        break;
      }
      case ISD::SETGE:
      case ISD::SETOGE:
        cmp = CurDAG->getMachineNode(CmpLeOpc, dl, MVT::f64, RHS, LHS);
        break;
      case ISD::SETUGE: {
        // !(LHS < RHS) == (LHS >= RHS) || unordered
        SDNode *Lt =
            CurDAG->getMachineNode(CmpLtOpc, dl, MVT::f64, LHS, RHS);
        cmp = CurDAG->getMachineNode(Alpha::CMPTEQ, dl, MVT::f64,
                                     SDValue(Lt, 0),
                                     CurDAG->getRegister(Alpha::F31, MVT::f64));
        break;
      }
      case ISD::SETONE: {
        // Ordered not-equal: (LHS < RHS) || (RHS < LHS); false on NaN.
        SDNode *Lt1 =
            CurDAG->getMachineNode(CmpLtOpc, dl, MVT::f64, LHS, RHS);
        SDNode *Lt2 =
            CurDAG->getMachineNode(CmpLtOpc, dl, MVT::f64, RHS, LHS);
        cmp = CurDAG->getMachineNode(Alpha::ADDT, dl, MVT::f64, SDValue(Lt1, 0),
                                     SDValue(Lt2, 0));
        break;
      }
      case ISD::SETNE:
      case ISD::SETUNE: {
        // !(LHS == RHS) is true on both unequal ordered values and NaN.
        SDNode *Eq =
            CurDAG->getMachineNode(CmpEqOpc, dl, MVT::f64, LHS, RHS);
        cmp = CurDAG->getMachineNode(Alpha::CMPTEQ, dl, MVT::f64,
                                     SDValue(Eq, 0),
                                     CurDAG->getRegister(Alpha::F31, MVT::f64));
        break;
      }
      case ISD::SETO: {
        SDNode *Un =
            CurDAG->getMachineNode(CmpUnOpc, dl, MVT::f64, LHS, RHS);
        cmp = CurDAG->getMachineNode(Alpha::CMPTEQ, dl, MVT::f64,
                                     SDValue(Un, 0),
                                     CurDAG->getRegister(Alpha::F31, MVT::f64));
        break;
      }
      case ISD::SETUO:
        cmp = CurDAG->getMachineNode(CmpUnOpc, dl, MVT::f64, LHS, RHS);
        break;
      }

      SDValue IntCmp;
      if (Subtarget->hasFIX()) {
        IntCmp = SDValue(
            CurDAG->getMachineNode(Alpha::FTOIT, dl, MVT::i64, SDValue(cmp, 0)),
            0);
      } else {
        int FI = MF->getFrameInfo().CreateStackObject(8, Align(8), false);
        SDValue TFI = CurDAG->getTargetFrameIndex(FI, MVT::i32);
        SDValue Zero = CurDAG->getRegister(Alpha::R31, MVT::i64);
        SDValue StOps[] = {SDValue(cmp, 0), TFI, Zero, CurDAG->getEntryNode()};
        SDValue St = SDValue(
            CurDAG->getMachineNode(Alpha::STT, dl, MVT::Other, StOps), 0);
        IntCmp = SDValue(
            CurDAG->getMachineNode(Alpha::LDQ, dl, MVT::i64, MVT::Other, TFI,
                                   Zero, St),
            0);
      }
      ReplaceNode(N, CurDAG->getMachineNode(
                         Alpha::CMPULT, dl, MVT::i64,
                         CurDAG->getRegister(Alpha::R31, MVT::i64), IntCmp));
      return;
    }
    break;

  case ISD::AND: {
    ConstantSDNode* SC = NULL;
    ConstantSDNode* MC = NULL;
    if (N->getOperand(0).getOpcode() == ISD::SRL &&
        (MC = dyn_cast<ConstantSDNode>(N->getOperand(1))) &&
        (SC = dyn_cast<ConstantSDNode>(N->getOperand(0).getOperand(1)))) {
      uint64_t sval = SC->getZExtValue();
      uint64_t mval = MC->getZExtValue();
      if (sval == 0 || sval >= 64)
        break;
      // Prefer 1-instruction byte/word/longword extract when shift is a byte
      // multiple (extbl/extwl/extll with literal byte offset).
      if ((sval & 7) == 0) {
        unsigned ByteOff = sval >> 3;
        if (mval == 0xFFULL) {
          ReplaceNode(N, CurDAG->getMachineNode(Alpha::EXTBLi, dl, MVT::i64,
                                                N->getOperand(0).getOperand(0),
                                                getI64Imm(ByteOff)));
          return;
        }
        if (mval == 0xFFFFULL) {
          ReplaceNode(N, CurDAG->getMachineNode(Alpha::EXTWLi, dl, MVT::i64,
                                                N->getOperand(0).getOperand(0),
                                                getI64Imm(ByteOff)));
          return;
        }
        if (mval == 0xFFFFFFFFULL) {
          ReplaceNode(N, CurDAG->getMachineNode(Alpha::EXTLLi, dl, MVT::i64,
                                                N->getOperand(0).getOperand(0),
                                                getI64Imm(ByteOff)));
          return;
        }
      }
      // If the result is a zap, let the autogened stuff handle it.
      if (get_zapImm(N->getOperand(0), mval))
        break;
      // given mask X, and shift S, we want to see if there is any zap in the
      // mask if we play around with the bottom S bits
      uint64_t dontcare = (~0ULL) >> (64 - sval);
      uint64_t mask = mval << sval;

      if (get_zapImm(mask | dontcare))
        mask = mask | dontcare;

      if (get_zapImm(mask)) {
        SDValue Z =
          SDValue(CurDAG->getMachineNode(Alpha::ZAPNOTi, dl, MVT::i64,
                                         N->getOperand(0).getOperand(0),
                                         getI64Imm(get_zapImm(mask))), 0);
        ReplaceNode(N, CurDAG->getMachineNode(Alpha::SRLi, dl, MVT::i64, Z,
                                              getI64Imm(sval)));
        return;
      }
    }
    // Counterpart for (and (shl X, C1), C2):
    //   1. Byte-aligned shift of masked low byte/word/longword -> 1-instruction
    //      `insbl`/`inswl`/`insll` (since DAGCombiner canonicalizes
    //      `(shl (and X, M), C1)` into `(and (shl X, C1), M << C1)`).
    //   2. Otherwise, if `(C2 >> C1)` is a zap mask (allowing don't-care bits
    //      in the top C1 positions shifted out by sll), emit `zapnot` + `sll`.
    if (N->getOperand(0).getOpcode() == ISD::SHL &&
        (MC = dyn_cast<ConstantSDNode>(N->getOperand(1))) &&
        (SC = dyn_cast<ConstantSDNode>(N->getOperand(0).getOperand(1)))) {
      uint64_t sval = SC->getZExtValue();
      uint64_t mval = MC->getZExtValue();
      if (sval > 0 && sval < 64) {
        if ((sval & 7) == 0) {
          unsigned ByteOff = sval >> 3;
          uint64_t UnshiftedMask = mval >> sval;
          if (UnshiftedMask == 0xFFULL) {
            ReplaceNode(N, CurDAG->getMachineNode(
                               Alpha::INSBLi, dl, MVT::i64,
                               N->getOperand(0).getOperand(0),
                               getI64Imm(ByteOff)));
            return;
          }
          if (UnshiftedMask == 0xFFFFULL) {
            ReplaceNode(N, CurDAG->getMachineNode(
                               Alpha::INSWLi, dl, MVT::i64,
                               N->getOperand(0).getOperand(0),
                               getI64Imm(ByteOff)));
            return;
          }
          if (UnshiftedMask == 0xFFFFFFFFULL) {
            ReplaceNode(N, CurDAG->getMachineNode(
                               Alpha::INSLLi, dl, MVT::i64,
                               N->getOperand(0).getOperand(0),
                               getI64Imm(ByteOff)));
            return;
          }
        }
        if (!get_zapImm(N->getOperand(0), mval)) {
          uint64_t dontcareHi = (~0ULL) << (64 - sval);
          uint64_t mask = mval >> sval;
          if (get_zapImm(mask | dontcareHi))
            mask |= dontcareHi;
          if (uint64_t ZM = get_zapImm(mask)) {
            SDValue Z = SDValue(
                CurDAG->getMachineNode(Alpha::ZAPNOTi, dl, MVT::i64,
                                       N->getOperand(0).getOperand(0),
                                       getI64Imm(ZM)),
                0);
            ReplaceNode(N, CurDAG->getMachineNode(Alpha::SLi, dl, MVT::i64, Z,
                                                  getI64Imm(sval)));
            return;
          }
        }
      }
    }
    break;
  }

  case ISD::MUL: {
    // 2-instruction factored s4/s8 strength reduction for constant multiplies
    // that otherwise take 3 instructions or a 7-23 cycle hardware multiply.
    if (N->getValueType(0) != MVT::i64)
      break;
    auto *CN = dyn_cast<ConstantSDNode>(N->getOperand(1));
    if (!CN)
      break;
    uint64_t UVal = CN->getZExtValue();
    int64_t SVal = CN->getSExtValue();
    // Skip trivial, single-insn {3,5,7,9}, power-of-2, and 2^k +/- 1 cases
    // already matched directly by TableGen patterns.
    if (UVal <= 9 || isPowerOf2_64(UVal) || isPowerOf2_64(UVal + 1) ||
        isPowerOf2_64(UVal - 1))
      break;

    SDValue X = N->getOperand(0);
    auto getSmallFactorOpc = [](uint64_t M) -> unsigned {
      switch (M) {
      case 3: return Alpha::S4SUBQr;
      case 5: return Alpha::S4ADDQr;
      case 7: return Alpha::S8SUBQr;
      case 9: return Alpha::S8ADDQr;
      default: return 0;
      }
    };
    auto emitSmallFactor = [&](SDValue V, uint64_t M) -> SDValue {
      unsigned Opc = getSmallFactorOpc(M);
      return SDValue(CurDAG->getMachineNode(Opc, dl, MVT::i64, V, V), 0);
    };

    // Case 1: UVal = (1 << TZ) * M where M in {3, 5, 7, 9}
    // (e.g. *6, *10, *12, *14, *18, *20, *24, *28, *36, *40, *48, *56, *72, *80).
    unsigned TZ = llvm::countr_zero(UVal);
    if (TZ > 0 && TZ < 64) {
      uint64_t Odd = UVal >> TZ;
      if (getSmallFactorOpc(Odd)) {
        SDValue T = emitSmallFactor(X, Odd);
        SDNode *Res = nullptr;
        if (TZ == 1)
          Res = CurDAG->getMachineNode(Alpha::ADDQr, dl, MVT::i64, T, T);
        else if (TZ == 2)
          Res = CurDAG->getMachineNode(
              Alpha::S4ADDQr, dl, MVT::i64, T,
              CurDAG->getRegister(Alpha::R31, MVT::i64));
        else if (TZ == 3)
          Res = CurDAG->getMachineNode(
              Alpha::S8ADDQr, dl, MVT::i64, T,
              CurDAG->getRegister(Alpha::R31, MVT::i64));
        else
          Res = CurDAG->getMachineNode(Alpha::SLi, dl, MVT::i64, T,
                                       getI64Imm(TZ));
        ReplaceNode(N, Res);
        return;
      }
    }

    // Case 2: UVal = M1 * M2 where M1, M2 in {3, 5, 7, 9}
    // (e.g. *21, *25, *27, *35, *45, *49, *81).
    for (uint64_t M1 : {3ULL, 5ULL, 7ULL, 9ULL}) {
      if (UVal % M1 == 0 && getSmallFactorOpc(UVal / M1)) {
        SDValue T = emitSmallFactor(X, M1);
        SDValue Res = emitSmallFactor(T, UVal / M1);
        ReplaceNode(N, Res.getNode());
        return;
      }
    }

    // Case 3: UVal = (1 << K) + 8 (K >= 4) -> s8addq X, (sll X, K).
    if (UVal > 8 && isPowerOf2_64(UVal - 8)) {
      unsigned K = Log2_64(UVal - 8);
      SDValue Sh = SDValue(
          CurDAG->getMachineNode(Alpha::SLi, dl, MVT::i64, X, getI64Imm(K)), 0);
      ReplaceNode(N, CurDAG->getMachineNode(Alpha::S8ADDQr, dl, MVT::i64, X,
                                            Sh));
      return;
    }

    // Case 4: Negated single-factor (-3, -5, -7, -9) -> subq $31, factor(X).
    if (SVal < 0 && SVal >= -9) {
      uint64_t Pos = static_cast<uint64_t>(-SVal);
      if (getSmallFactorOpc(Pos)) {
        SDValue T = emitSmallFactor(X, Pos);
        ReplaceNode(N, CurDAG->getMachineNode(
                           Alpha::SUBQr, dl, MVT::i64,
                           CurDAG->getRegister(Alpha::R31, MVT::i64), T));
        return;
      }
    }
    break;
  }

  }

  SelectCode(N);
}

void AlphaDAGToDAGISel::SelectCALL(SDNode *N) {
  SDValue Chain = N->getOperand(0);
  SDValue Addr = N->getOperand(1);
  SDValue InFlag;
  unsigned NumOps = N->getNumOperands();
  if (N->getOperand(NumOps - 1).getValueType() == MVT::Glue) {
    InFlag = N->getOperand(NumOps - 1);
    --NumOps;
  }
  SDLoc dl(N);

  // Preserve the real argument physical register uses and call-preserved
  // RegMask operands passed from AlphaTargetLowering::LowerCall.
  SmallVector<SDValue, 10> ExtraOps;
  for (unsigned I = 2; I != NumOps; ++I)
    ExtraOps.push_back(N->getOperand(I));

  bool IsDirect = Addr.getOpcode() == ISD::TargetGlobalAddress ||
                  Addr.getOpcode() == ISD::TargetExternalSymbol;
  if (IsDirect && getTargetMachine().getTargetTriple().isOSBinFormatCOFF()) {
    SmallVector<SDValue, 12> Ops;
    Ops.push_back(Addr);
    Ops.append(ExtraOps.begin(), ExtraOps.end());
    Ops.push_back(Chain);
    if (InFlag)
      Ops.push_back(InFlag);
    CurDAG->SelectNodeTo(N, Alpha::BSR,
                         CurDAG->getVTList(MVT::Other, MVT::Glue), Ops);
    return;
  }

  // ELF direct calls use the atomic CALL_ELF_LIT pseudo so LDQl (!literal),
  // JSRl (!lituse_jsr), and the post-call !gpdisp $gp reload stay bundled.
  if (IsDirect) {
    SmallVector<SDValue, 12> Ops;
    Ops.push_back(Addr);
    Ops.append(ExtraOps.begin(), ExtraOps.end());
    Ops.push_back(Chain);
    if (InFlag)
      Ops.push_back(InFlag);
    CurDAG->SelectNodeTo(N, Alpha::CALL_ELF_LIT,
                         CurDAG->getVTList(MVT::Other, MVT::Glue), Ops);
    return;
  }

  Chain = CurDAG->getCopyToReg(Chain, dl, Alpha::R27, Addr, InFlag);
  InFlag = Chain.getValue(1);
  SmallVector<SDValue, 12> Ops;
  Ops.append(ExtraOps.begin(), ExtraOps.end());
  Ops.push_back(Chain);
  Ops.push_back(InFlag);
  CurDAG->SelectNodeTo(N, Alpha::JSR,
                       CurDAG->getVTList(MVT::Other, MVT::Glue), Ops);
}


AlphaDAGToDAGISelPass::AlphaDAGToDAGISelPass(AlphaTargetMachine &TM,
                                             CodeGenOptLevel OptLevel)
    : SelectionDAGISelPass(std::make_unique<AlphaDAGToDAGISel>(TM, OptLevel)) {}

/// createAlphaISelDag - This pass converts a legalized DAG into an
/// Alpha-specific DAG, ready for instruction scheduling.
///
FunctionPass *llvm::createAlphaISelDag(AlphaTargetMachine &TM,
                                       CodeGenOptLevel OptLevel) {
  return new AlphaDAGToDAGISelLegacy(TM, OptLevel);
}
