//===-- AlphaISelLowering.cpp - Alpha DAG Lowering Implementation ---------===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
// This file implements the AlphaISelLowering class.
//
//===----------------------------------------------------------------------===//

#include "AlphaISelLowering.h"
#include "AlphaMachineFunctionInfo.h"
#include "AlphaTargetMachine.h"
#include "llvm/CodeGen/CallingConvLower.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/TargetLoweringObjectFileImpl.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Type.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"
#include <iterator>
using namespace llvm;

/// AddLiveIn - This helper function adds the specified physical register to the
/// MachineFunction as a live in value.  It also creates a corresponding virtual
/// register for it.
static unsigned AddLiveIn(MachineFunction &MF, unsigned PReg,
                          const TargetRegisterClass *RC) {
  assert(RC->contains(PReg) && "Not the correct regclass!");
  unsigned VReg = MF.getRegInfo().createVirtualRegister(RC);
  MF.getRegInfo().addLiveIn(PReg, VReg);
  return VReg;
}

static bool has32BitPointers(const SelectionDAG &DAG) {
  return DAG.getDataLayout().getPointerSizeInBits() == 32;
}

static bool isWindowsAlpha(const SelectionDAG &DAG) {
  return DAG.getMachineFunction().getTarget().getTargetTriple().isOSWindows();
}

static bool shouldSignExtendI32(EVT FromVT, EVT ToVT) {
  return FromVT == MVT::i32 && ToVT == MVT::i64;
}

static SDValue signExtendI32(SelectionDAG &DAG, const SDLoc &DL,
                             SDValue Value) {
  if (Value.getValueType() == MVT::i32)
    return DAG.getNode(ISD::SIGN_EXTEND, DL, MVT::i64, Value);

  return DAG.getNode(ISD::SIGN_EXTEND_INREG, DL, MVT::i64, Value,
                     DAG.getValueType(MVT::i32));
}

static SDValue loadPointer(SelectionDAG &DAG, const SDLoc &DL, SDValue Chain,
                           SDValue Ptr, MachinePointerInfo PtrInfo) {
  if (has32BitPointers(DAG))
    return DAG.getExtLoad(ISD::SEXTLOAD, DL, MVT::i64, Chain, Ptr, PtrInfo,
                          MVT::i32);
  return DAG.getLoad(MVT::i64, DL, Chain, Ptr, PtrInfo);
}

static SDValue storePointer(SelectionDAG &DAG, const SDLoc &DL, SDValue Chain,
                            SDValue Value, SDValue Ptr,
                            MachinePointerInfo PtrInfo) {
  if (has32BitPointers(DAG))
    return DAG.getTruncStore(Chain, DL, Value, Ptr, PtrInfo, MVT::i32);
  return DAG.getStore(Chain, DL, Value, Ptr, PtrInfo);
}

AlphaTargetLowering::AlphaTargetLowering(const TargetMachine &TM,
                                         const AlphaSubtarget &STI)
  : TargetLowering(TM, STI) {
  // Set up the TargetLowering object.
  //I am having problems with shr n i8 1
  setBooleanContents(ZeroOrOneBooleanContent);
  setBooleanVectorContents(ZeroOrOneBooleanContent); // FIXME: Is this correct?

  addRegisterClass(MVT::i64, &Alpha::GPRCRegClass);
  addRegisterClass(MVT::f64, &Alpha::F8RCRegClass);
  addRegisterClass(MVT::f32, &Alpha::F4RCRegClass);

  // We want to custom lower some of our intrinsics.
  setOperationAction(ISD::INTRINSIC_WO_CHAIN, MVT::Other, Custom);
  // llvm.localaddress and llvm.eh.recoverfp for Windows SEH, whose pointer
  // results are i32 under -mtaso (see ReplaceNodeResults).
  if (STI.getTargetTriple().isOSWindows()) {
    setOperationAction(ISD::INTRINSIC_WO_CHAIN, MVT::i32, Custom);
    setOperationAction(ISD::INTRINSIC_WO_CHAIN, MVT::i64, Custom);
  }

  setLoadExtAction(ISD::EXTLOAD, MVT::i64, MVT::i1, Promote);
  setLoadExtAction(ISD::EXTLOAD, MVT::f64, MVT::f32, Expand);

  setLoadExtAction(ISD::ZEXTLOAD, MVT::i64, MVT::i1, Promote);
  setLoadExtAction(ISD::ZEXTLOAD, MVT::i64, MVT::i32, Expand);

  setLoadExtAction(ISD::SEXTLOAD, MVT::i64, MVT::i1, Promote);
  setLoadExtAction(ISD::SEXTLOAD, MVT::i64, MVT::i8, Expand);
  setLoadExtAction(ISD::SEXTLOAD, MVT::i64, MVT::i16, Expand);

  setTruncStoreAction(MVT::f64, MVT::f32, Expand);

  //  setOperationAction(ISD::BRIND,        MVT::Other,   Expand);
  setOperationAction(ISD::BR_JT,        MVT::Other, Expand);
  setOperationAction(ISD::BR_CC,        MVT::Other, Expand);
  setOperationAction(ISD::BR_CC,        MVT::i64,   Expand);
  setOperationAction(ISD::BR_CC,        MVT::f32,   Expand);
  setOperationAction(ISD::BR_CC,        MVT::f64,   Expand);
  setOperationAction(ISD::SELECT_CC,    MVT::Other, Expand);
  setOperationAction(ISD::SELECT_CC,    MVT::i64,   Expand);
  setOperationAction(ISD::SELECT_CC,    MVT::f32,   Expand);
  setOperationAction(ISD::SELECT_CC,    MVT::f64,   Expand);

  setOperationAction(ISD::SIGN_EXTEND_INREG, MVT::i1, Expand);
  if (!STI.hasBWX()) {
    setOperationAction(ISD::SIGN_EXTEND_INREG, MVT::i8, Expand);
    setOperationAction(ISD::SIGN_EXTEND_INREG, MVT::i16, Expand);
  }

  setOperationAction(ISD::FREM, MVT::f32, Expand);
  setOperationAction(ISD::FREM, MVT::f64, Expand);

  setOperationAction(ISD::UINT_TO_FP, MVT::i64, Expand);
  setOperationAction(ISD::SINT_TO_FP, MVT::i64, Custom);
  setOperationAction(ISD::FP_TO_UINT, MVT::i64, Expand);
  setOperationAction(ISD::FP_TO_SINT, MVT::i64, Custom);

  if (STI.hasCT()) {
    setOperationAction(ISD::CTPOP, MVT::i64, Legal);
    setOperationAction(ISD::CTTZ, MVT::i64, Legal);
    setOperationAction(ISD::CTLZ, MVT::i64, Legal);
  } else {
    setOperationAction(ISD::CTPOP, MVT::i64, Expand);
    setOperationAction(ISD::CTTZ, MVT::i64, Expand);
    setOperationAction(ISD::CTLZ, MVT::i64, Expand);
  }
  setOperationAction(ISD::BSWAP    , MVT::i64, Expand);
  setOperationAction(ISD::ROTL     , MVT::i64, Expand);
  setOperationAction(ISD::ROTR     , MVT::i64, Expand);

  setOperationAction(ISD::SREM     , MVT::i64, Custom);
  setOperationAction(ISD::UREM     , MVT::i64, Custom);
  setOperationAction(ISD::SDIV     , MVT::i64, Custom);
  setOperationAction(ISD::UDIV     , MVT::i64, Custom);

  setOperationAction(ISD::ADDC     , MVT::i64, Expand);
  setOperationAction(ISD::ADDE     , MVT::i64, Expand);
  setOperationAction(ISD::SUBC     , MVT::i64, Expand);
  setOperationAction(ISD::SUBE     , MVT::i64, Expand);

  setOperationAction(ISD::UMUL_LOHI, MVT::i64, Expand);
  setOperationAction(ISD::SMUL_LOHI, MVT::i64, Expand);

  setOperationAction(ISD::SRL_PARTS, MVT::i64, Expand);
  setOperationAction(ISD::SRA_PARTS, MVT::i64, Expand);
  setOperationAction(ISD::SHL_PARTS, MVT::i64, Expand);

  // We don't support sin/cos/pow; hardware sqrt requires FIX (EV6+).
  setOperationAction(ISD::FSIN , MVT::f64, Expand);
  setOperationAction(ISD::FCOS , MVT::f64, Expand);
  setOperationAction(ISD::FSIN , MVT::f32, Expand);
  setOperationAction(ISD::FCOS , MVT::f32, Expand);

  setOperationAction(ISD::FSQRT, MVT::f64, STI.hasFIX() ? Legal : Expand);
  setOperationAction(ISD::FSQRT, MVT::f32, STI.hasFIX() ? Legal : Expand);

  setOperationAction(ISD::FPOW , MVT::f32, Expand);
  setOperationAction(ISD::FPOW , MVT::f64, Expand);

  setOperationAction(ISD::FMA, MVT::f64, Expand);
  setOperationAction(ISD::FMA, MVT::f32, Expand);

  setOperationAction(ISD::SETCC, MVT::f32, Promote);

  setOperationAction(ISD::BITCAST, MVT::f32, Expand);
  if (!STI.hasFIX()) {
    setOperationAction(ISD::BITCAST, MVT::f64, Expand);
    setOperationAction(ISD::BITCAST, MVT::i64, Expand);
    setOperationAction(ISD::SELECT, MVT::f32, Expand);
    setOperationAction(ISD::SELECT, MVT::f64, Expand);
  }

  setOperationAction(ISD::EH_LABEL, MVT::Other, Expand);

  // Not implemented yet.
  setOperationAction(ISD::STACKSAVE, MVT::Other, Expand);
  setOperationAction(ISD::STACKRESTORE, MVT::Other, Expand);
  // Windows probes alloca'd stack when the function asks for inline probes;
  // lowerDYNAMIC_STACKALLOC otherwise defers to the expansion.
  setOperationAction(ISD::DYNAMIC_STACKALLOC, MVT::i64,
                     STI.getTargetTriple().isOSWindows() ? Custom : Expand);

  // We want to legalize GlobalAddress and ConstantPool and
  // ExternalSymbols nodes into the appropriate instructions to
  // materialize the address.
  setOperationAction(ISD::GlobalAddress,  MVT::i64, Custom);
  setOperationAction(ISD::ConstantPool,   MVT::i64, Custom);
  setOperationAction(ISD::ExternalSymbol, MVT::i64, Custom);
  setOperationAction(ISD::GlobalTLSAddress, MVT::i64, Custom);

  setOperationAction(ISD::VASTART, MVT::Other, Custom);
  setOperationAction(ISD::VAEND,   MVT::Other, Expand);
  setOperationAction(ISD::VACOPY,  MVT::Other, Custom);
  setOperationAction(ISD::VAARG,   MVT::Other, Custom);
  setOperationAction(ISD::VAARG,   MVT::i32,   Custom);

  setOperationAction(ISD::JumpTable, MVT::i64, Custom);

  setMaxAtomicSizeInBitsSupported(64);
  setMinCmpXchgSizeInBits(32);
  setOperationAction(ISD::ATOMIC_LOAD,  MVT::i64, Expand);
  setOperationAction(ISD::ATOMIC_STORE, MVT::i64, Expand);

  setStackPointerRegisterToSaveRestore(Alpha::R30);

  // Alpha fetches and slots instructions in naturally aligned 16-byte groups.
  // Keep loop headers and function entries on a fetch boundary.
  setMinFunctionAlignment(Align(16));
  setPrefFunctionAlignment(Align(16));
  setPrefLoopAlignment(Align(16));

  computeRegisterProperties(STI.getRegisterInfo());
}

EVT AlphaTargetLowering::getSetCCResultType(const DataLayout &DL,
                                            LLVMContext &Context,
                                            EVT VT) const {
  return MVT::i64;
}

const char *AlphaTargetLowering::getTargetNodeName(unsigned Opcode) const {
  switch (Opcode) {
  default: return 0;
  case AlphaISD::CVTQT_: return "Alpha::CVTQT_";
  case AlphaISD::CVTQS_: return "Alpha::CVTQS_";
  case AlphaISD::CVTTQ_: return "Alpha::CVTTQ_";
  case AlphaISD::GPRelHi: return "Alpha::GPRelHi";
  case AlphaISD::GPRelLo: return "Alpha::GPRelLo";
  case AlphaISD::RelLit: return "Alpha::RelLit";
  case AlphaISD::TPRelHi:
    return "Alpha::TPRelHi";
  case AlphaISD::TPRelLo:
    return "Alpha::TPRelLo";
  case AlphaISD::GOTTPRel:
    return "Alpha::GOTTPRel";
  case AlphaISD::RDUNIQUE:
    return "Alpha::RDUNIQUE";
  case AlphaISD::GlobalRetAddr: return "Alpha::GlobalRetAddr";
  case AlphaISD::CALL:   return "Alpha::CALL";
  case AlphaISD::TC_RETURN: return "Alpha::TC_RETURN";
  case AlphaISD::DivCall: return "Alpha::DivCall";
  case AlphaISD::RET_FLAG: return "Alpha::RET_FLAG";
  case AlphaISD::COND_BRANCH_I: return "Alpha::COND_BRANCH_I";
  case AlphaISD::COND_BRANCH_F: return "Alpha::COND_BRANCH_F";
  case AlphaISD::PROBED_ALLOCA:
    return "Alpha::PROBED_ALLOCA";
  }
}

static SDValue LowerJumpTable(SDValue Op, SelectionDAG &DAG) {
  EVT PtrVT = Op.getValueType();
  JumpTableSDNode *JT = cast<JumpTableSDNode>(Op);
  SDValue JTI = DAG.getTargetJumpTable(JT->getIndex(), PtrVT);
  // FIXME there isn't really any debug info here
  SDLoc dl(Op);

  SDValue Hi = DAG.getNode(AlphaISD::GPRelHi,  dl, MVT::i64, JTI,
                             DAG.getGLOBAL_OFFSET_TABLE(MVT::i64));
  SDValue Lo = DAG.getNode(AlphaISD::GPRelLo, dl, MVT::i64, JTI, Hi);
  return Lo;
}

//http://www.cs.arizona.edu/computer.help/policy/DIGITAL_unix/
//AA-PY8AC-TET1_html/callCH3.html#BLOCK21

//For now, just use variable size stack frame format

//In a standard call, the first six items are passed in registers $16
//- $21 and/or registers $f16 - $f21. (See Section 4.1.2 for details
//of argument-to-register correspondence.) The remaining items are
//collected in a memory argument list that is a naturally aligned
//array of quadwords. In a standard call, this list, if present, must
//be passed at 0(SP).
//7 ... n         0(SP) ... (n-7)*8(SP)

// //#define FP    $15
// //#define RA    $26
// //#define PV    $27
// //#define GP    $29
// //#define SP    $30

#define GET_CALLING_CONV_IMPL
#include "AlphaGenCallingConv.inc"

/// Tail calls are made only where NTUW describes them: the epilogue releases
/// the frame and branches to a callee in the same image (a direct br), with
/// every argument in a register.
bool AlphaTargetLowering::isEligibleForTailCall(
    const TargetLowering::CallLoweringInfo &CLI, unsigned NumBytes) const {
  MachineFunction &MF = CLI.DAG.getMachineFunction();
  const Function &Caller = MF.getFunction();
  if (!MF.getSubtarget().getTargetTriple().usesNTRISCTableUnwind())
    return false;
  if (NumBytes != 0 || CLI.IsVarArg || Caller.isVarArg())
    return false;
  if (CLI.CallConv != Caller.getCallingConv())
    return false;
  // Funclets address the parent frame; keep calls in EH functions ordinary.
  if (Caller.hasPersonalityFn())
    return false;
  // The callee must be reachable with a direct branch.
  if (!isa<GlobalAddressSDNode>(CLI.Callee) &&
      !isa<ExternalSymbolSDNode>(CLI.Callee))
    return false;
  if (const auto *G = dyn_cast<GlobalAddressSDNode>(CLI.Callee))
    if (G->getGlobal()->hasDLLImportStorageClass())
      return false;
  for (const ISD::OutputArg &Out : CLI.Outs)
    if (Out.Flags.isByVal() || Out.Flags.isSRet() || Out.Flags.isInAlloca())
      return false;
  for (const Argument &Arg : Caller.args())
    if (Arg.hasByValAttr() || Arg.hasStructRetAttr() || Arg.hasInAllocaAttr())
      return false;
  return true;
}

SDValue AlphaTargetLowering::LowerCall(
    TargetLowering::CallLoweringInfo &CLI,
    SmallVectorImpl<SDValue> &InVals) const {
  SDValue Chain = CLI.Chain;
  SDValue Callee = CLI.Callee;
  CallingConv::ID CallConv = CLI.CallConv;
  bool isVarArg = CLI.IsVarArg;
  const SmallVectorImpl<ISD::OutputArg> &Outs = CLI.Outs;
  const SmallVectorImpl<SDValue> &OutVals = CLI.OutVals;
  const SmallVectorImpl<ISD::InputArg> &Ins = CLI.Ins;
  const SDLoc &dl = CLI.DL;
  SelectionDAG &DAG = CLI.DAG;

  // Analyze operands of the call, assigning locations to each operand.
  SmallVector<CCValAssign, 16> ArgLocs;
  CCState CCInfo(CallConv, isVarArg, DAG.getMachineFunction(),
		 ArgLocs, *DAG.getContext());

  CCInfo.AnalyzeCallOperands(Outs, CC_Alpha);

  unsigned NumBytes = CCInfo.getStackSize();

  if (CLI.IsTailCall)
    CLI.IsTailCall = isEligibleForTailCall(CLI, NumBytes);
  if (!CLI.IsTailCall && CLI.CB && CLI.CB->isMustTailCall())
    report_fatal_error("failed to perform tail call elimination on a call "
                       "site marked musttail");
  bool IsTailCall = CLI.IsTailCall;
  if (IsTailCall)
    DAG.getMachineFunction().getFrameInfo().setHasTailCall();

  if (!IsTailCall)
    Chain = DAG.getCALLSEQ_START(Chain, NumBytes, 0, dl);

  SmallVector<std::pair<unsigned, SDValue>, 4> RegsToPass;
  SmallVector<SDValue, 12> MemOpChains;
  SDValue StackPtr;

  // Walk the register/memloc assignments, inserting copies/loads.
  for (unsigned i = 0, e = ArgLocs.size(); i != e; ++i) {
    CCValAssign &VA = ArgLocs[i];
    ISD::ArgFlagsTy Flags = Outs[i].Flags;
    SDValue Arg = OutVals[i];

    // Both Alpha OSF/ELF and Windows NT ABIs require 32-bit integer arguments
    // to be canonically sign-extended to 64 bits.
    if (Flags.isByVal()) {
      assert(VA.isMemLoc() && "ByVal arguments are passed on the stack");
      if (StackPtr.getNode() == 0)
        StackPtr = DAG.getCopyFromReg(Chain, dl, Alpha::R30, MVT::i64);
      SDValue PtrOff = DAG.getNode(
          ISD::ADD, dl, getPointerTy(DAG.getDataLayout()), StackPtr,
          DAG.getIntPtrConstant(VA.getLocMemOffset(), dl));
      SDValue SizeNode = DAG.getConstant(Flags.getByValSize(), dl, MVT::i64);
      MemOpChains.push_back(DAG.getMemcpy(
          Chain, dl, PtrOff, Arg, SizeNode, Flags.getNonZeroByValAlign(),
          Flags.getNonZeroByValAlign(), /*isVolatile=*/false,
          /*AlwaysInline=*/false, /*CI=*/nullptr, std::nullopt,
          MachinePointerInfo(), MachinePointerInfo()));
      continue;
    }

    if (shouldSignExtendI32(Outs[i].ArgVT, VA.getLocVT())) {
      Arg = signExtendI32(DAG, dl, Arg);
    } else {
      // Promote the value if needed.
      switch (VA.getLocInfo()) {
      default:
        llvm_unreachable("Unknown loc info!");
      case CCValAssign::Full:
        break;
      case CCValAssign::SExt:
        Arg = DAG.getNode(ISD::SIGN_EXTEND, dl, VA.getLocVT(), Arg);
        break;
      case CCValAssign::ZExt:
        Arg = DAG.getNode(ISD::ZERO_EXTEND, dl, VA.getLocVT(), Arg);
        break;
      case CCValAssign::AExt:
        Arg = DAG.getNode(ISD::ANY_EXTEND, dl, VA.getLocVT(), Arg);
        break;
      }
    }

    // Arguments that can be passed on register must be kept at RegsToPass
    // vector
    if (VA.isRegLoc()) {
      RegsToPass.push_back(std::make_pair(VA.getLocReg(), Arg));

    } else {
      assert(VA.isMemLoc());

      if (StackPtr.getNode() == 0)
        StackPtr = DAG.getCopyFromReg(Chain, dl, Alpha::R30, MVT::i64);

      SDValue PtrOff = DAG.getNode(ISD::ADD, dl,
                                    getPointerTy(DAG.getDataLayout()),
                                    StackPtr,
                                    DAG.getIntPtrConstant(VA.getLocMemOffset(),
                                                          dl));

      MemOpChains.push_back(DAG.getStore(Chain, dl, Arg, PtrOff,
                                         MachinePointerInfo()));
    }
  }

  // Transform all store nodes into one single node because all store nodes are
  // independent of each other.
  if (!MemOpChains.empty())
    Chain = DAG.getNode(ISD::TokenFactor, dl, MVT::Other, MemOpChains);

  // Build a sequence of copy-to-reg nodes chained together with token chain and
  // flag operands which copy the outgoing args into registers.  The InFlag in
  // necessary since all emitted instructions must be stuck together.
  SDValue InFlag;
  for (unsigned i = 0, e = RegsToPass.size(); i != e; ++i) {
    Chain = DAG.getCopyToReg(Chain, dl, RegsToPass[i].first,
                             RegsToPass[i].second, InFlag);
    InFlag = Chain.getValue(1);
  }

  // Returns a chain & a flag for retval copy to use.
  SDVTList NodeTys = DAG.getVTList(MVT::Other, MVT::Glue);
  SmallVector<SDValue, 8> Ops;
  Ops.push_back(Chain);

  bool IsCOFF = DAG.getMachineFunction().getTarget().getTargetTriple()
                    .isOSBinFormatCOFF();
  if (GlobalAddressSDNode *G = dyn_cast<GlobalAddressSDNode>(Callee)) {
    // On COFF, dllimport callees must be loaded from __imp_<sym> and called
    // indirectly via JSR rather than direct BSR.
    if (!IsCOFF || !G->getGlobal()->hasDLLImportStorageClass())
      Callee = DAG.getTargetGlobalAddress(G->getGlobal(), dl, MVT::i64,
                                          G->getOffset());
  } else if (ExternalSymbolSDNode *E = dyn_cast<ExternalSymbolSDNode>(Callee)) {
    Callee = DAG.getTargetExternalSymbol(E->getSymbol(), MVT::i64);
  }

  Ops.push_back(Callee);

  // Add argument registers to the end of the list so that they are
  // known live into the call.
  for (unsigned i = 0, e = RegsToPass.size(); i != e; ++i)
    Ops.push_back(DAG.getRegister(RegsToPass[i].first,
                                  RegsToPass[i].second.getValueType()));

  if (!IsTailCall) {
    const TargetRegisterInfo *TRI = DAG.getSubtarget().getRegisterInfo();
    const uint32_t *Mask =
        TRI->getCallPreservedMask(DAG.getMachineFunction(), CallConv);
    assert(Mask && "Missing call preserved mask for calling convention");
    Ops.push_back(DAG.getRegisterMask(Mask));
  }

  if (InFlag.getNode())
    Ops.push_back(InFlag);

  if (IsTailCall)
    return DAG.getNode(AlphaISD::TC_RETURN, dl, MVT::Other, Ops);

  Chain = DAG.getNode(AlphaISD::CALL, dl, NodeTys, Ops);
  InFlag = Chain.getValue(1);

  // Create the CALLSEQ_END node.
  Chain = DAG.getCALLSEQ_END(Chain, NumBytes, 0, InFlag, dl);
  InFlag = Chain.getValue(1);

  // Handle result values, copying them out of physregs into vregs that we
  // return.
  return LowerCallResult(Chain, InFlag, CallConv, isVarArg,
                         Ins, dl, DAG, InVals);
}

/// LowerCallResult - Lower the result values of a call into the
/// appropriate copies out of appropriate physical registers.
///
SDValue
AlphaTargetLowering::LowerCallResult(SDValue Chain, SDValue InFlag,
                                     CallingConv::ID CallConv, bool isVarArg,
                                     const SmallVectorImpl<ISD::InputArg> &Ins,
                                     const SDLoc &dl, SelectionDAG &DAG,
                                     SmallVectorImpl<SDValue> &InVals) const {

  // Assign locations to each value returned by this call.
  SmallVector<CCValAssign, 16> RVLocs;
  CCState CCInfo(CallConv, isVarArg, DAG.getMachineFunction(),
		 RVLocs, *DAG.getContext());

  CCInfo.AnalyzeCallResult(Ins, RetCC_Alpha);

  // Copy all of the result registers out of their specified physreg.
  for (unsigned i = 0; i != RVLocs.size(); ++i) {
    CCValAssign &VA = RVLocs[i];

    Chain = DAG.getCopyFromReg(Chain, dl, VA.getLocReg(),
                               VA.getLocVT(), InFlag).getValue(1);
    SDValue RetValue = Chain.getValue(0);
    InFlag = Chain.getValue(2);

    // If this is an 8/16/32-bit value, it is really passed promoted to 64
    // bits. Insert an assert[sz]ext to capture this, then truncate to the
    // right size.
    if (VA.getLocInfo() == CCValAssign::SExt)
      RetValue = DAG.getNode(ISD::AssertSext, dl, VA.getLocVT(), RetValue,
                             DAG.getValueType(VA.getValVT()));
    else if (VA.getLocInfo() == CCValAssign::ZExt)
      RetValue = DAG.getNode(ISD::AssertZext, dl, VA.getLocVT(), RetValue,
                             DAG.getValueType(VA.getValVT()));
    else if (shouldSignExtendI32(Ins[i].ArgVT, VA.getLocVT()))
      RetValue = DAG.getNode(ISD::AssertSext, dl, VA.getLocVT(), RetValue,
                             DAG.getValueType(MVT::i32));

    if (VA.getLocInfo() != CCValAssign::Full)
      RetValue = DAG.getNode(ISD::TRUNCATE, dl, VA.getValVT(), RetValue);

    InVals.push_back(RetValue);
  }

  return Chain;
}

SDValue
AlphaTargetLowering::LowerFormalArguments(SDValue Chain,
                                          CallingConv::ID CallConv, bool isVarArg,
                                          const SmallVectorImpl<ISD::InputArg>
                                            &Ins,
                                          const SDLoc &dl, SelectionDAG &DAG,
                                          SmallVectorImpl<SDValue> &InVals)
                                            const {

  MachineFunction &MF = DAG.getMachineFunction();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  AlphaMachineFunctionInfo *FuncInfo = MF.getInfo<AlphaMachineFunctionInfo>();

  SmallVector<CCValAssign, 16> ArgLocs;
  CCState CCInfo(CallConv, isVarArg, MF, ArgLocs, *DAG.getContext());
  CCInfo.AnalyzeFormalArguments(Ins, CC_Alpha);

  for (unsigned i = 0, e = ArgLocs.size(); i != e; ++i) {
    CCValAssign &VA = ArgLocs[i];
    ISD::ArgFlagsTy Flags = Ins[i].Flags;
    SDValue ArgVal;

    if (VA.isRegLoc()) {
      EVT RegVT = VA.getLocVT();
      const TargetRegisterClass *RC = nullptr;
      switch (RegVT.getSimpleVT().SimpleTy) {
      default:
        llvm_unreachable("Invalid value type!");
      case MVT::f64:
        RC = &Alpha::F8RCRegClass;
        break;
      case MVT::f32:
        RC = &Alpha::F4RCRegClass;
        break;
      case MVT::i64:
        RC = &Alpha::GPRCRegClass;
        break;
      }
      unsigned VReg = AddLiveIn(MF, VA.getLocReg(), RC);
      ArgVal = DAG.getCopyFromReg(Chain, dl, VReg, RegVT);
      if (Flags.isSExt() && RegVT == MVT::i64 && Ins[i].ArgVT.isInteger() &&
          Ins[i].ArgVT.getSizeInBits() < 64)
        ArgVal = DAG.getNode(ISD::AssertSext, dl, MVT::i64, ArgVal,
                             DAG.getValueType(Ins[i].ArgVT));
      else if (Flags.isZExt() && RegVT == MVT::i64 &&
               Ins[i].ArgVT.isInteger() && Ins[i].ArgVT.getSizeInBits() < 64)
        ArgVal = DAG.getNode(ISD::AssertZext, dl, MVT::i64, ArgVal,
                             DAG.getValueType(Ins[i].ArgVT));
    } else {
      assert(VA.isMemLoc());
      if (Flags.isByVal()) {
        unsigned Size = std::max(1u, Flags.getByValSize());
        int FI = MFI.CreateFixedObject(Size, VA.getLocMemOffset(),
                                       /*IsImmutable=*/false);
        ArgVal = DAG.getFrameIndex(FI, MVT::i64);
      } else {
        int FI = MFI.CreateFixedObject(8, VA.getLocMemOffset(),
                                       /*IsImmutable=*/true);
        SDValue FIN = DAG.getFrameIndex(FI, MVT::i64);
        ArgVal = DAG.getLoad(VA.getValVT(), dl, Chain, FIN,
                             MachinePointerInfo::getFixedStack(MF, FI));
      }
    }
    InVals.push_back(ArgVal);
  }

  // If the function takes variable arguments, spill the unallocated argument
  // registers into the register save area below incoming $30:
  //   [CFA - 96 .. CFA - 49]: $f16..$f21
  //   [CFA - 48 .. CFA -  1]: $16..$21  (VarArgsBase)
  //   [CFA +  0 ..         ]: stack overflow arguments
  if (isVarArg) {
    static const MCPhysReg IntArgRegs[] = {
        Alpha::R16, Alpha::R17, Alpha::R18, Alpha::R19, Alpha::R20, Alpha::R21};
    static const MCPhysReg FPArgRegs[] = {
        Alpha::F16, Alpha::F17, Alpha::F18, Alpha::F19, Alpha::F20, Alpha::F21};

    unsigned FirstUnalloc = CCInfo.getFirstUnallocated(IntArgRegs);
    unsigned VarArgsOff =
        FirstUnalloc < 6 ? FirstUnalloc * 8 : 48 + CCInfo.getStackSize();
    FuncInfo->setVarArgsOffset(VarArgsOff);

    // Ensure the base slot at CFA - 48 exists even if all 6 regs were fixed.
    int BaseFI = MFI.CreateFixedObject(8, -48, /*IsImmutable=*/false);
    FuncInfo->setVarArgsBase(BaseFI);

    SmallVector<SDValue, 12> MemOps;
    for (unsigned i = FirstUnalloc; i < 6; ++i) {
      int IntFI = (i == 0)
                      ? BaseFI
                      : MFI.CreateFixedObject(8, -8 * static_cast<int>(6 - i),
                                              /*IsImmutable=*/false);
      unsigned IntVReg = AddLiveIn(MF, IntArgRegs[i], &Alpha::GPRCRegClass);
      SDValue IntVal = DAG.getCopyFromReg(Chain, dl, IntVReg, MVT::i64);
      MemOps.push_back(DAG.getStore(Chain, dl, IntVal,
                                    DAG.getFrameIndex(IntFI, MVT::i64),
                                    MachinePointerInfo::getFixedStack(MF, IntFI)));

      int FPFI = MFI.CreateFixedObject(8, -8 * static_cast<int>(12 - i),
                                       /*IsImmutable=*/false);
      unsigned FPVReg = AddLiveIn(MF, FPArgRegs[i], &Alpha::F8RCRegClass);
      SDValue FPVal = DAG.getCopyFromReg(Chain, dl, FPVReg, MVT::f64);
      MemOps.push_back(DAG.getStore(Chain, dl, FPVal,
                                    DAG.getFrameIndex(FPFI, MVT::i64),
                                    MachinePointerInfo::getFixedStack(MF, FPFI)));
    }
    if (!MemOps.empty())
      Chain = DAG.getNode(ISD::TokenFactor, dl, MVT::Other, MemOps);
  }

  return Chain;
}

SDValue
AlphaTargetLowering::LowerReturn(SDValue Chain,
                                 CallingConv::ID CallConv, bool isVarArg,
                                 const SmallVectorImpl<ISD::OutputArg> &Outs,
                                 const SmallVectorImpl<SDValue> &OutVals,
                                 const SDLoc &dl, SelectionDAG &DAG) const {
  // Both Windows and ELF save $26 as a callee-saved register in the prologue,
  // so it is restored in the epilogue without copying through GlobalRetAddr.
  SmallVector<CCValAssign, 16> RVLocs;
  CCState CCInfo(CallConv, isVarArg, DAG.getMachineFunction(), RVLocs,
                 *DAG.getContext());
  CCInfo.AnalyzeReturn(Outs, RetCC_Alpha);

  SDValue Glue;
  SmallVector<SDValue, 4> RetOps(1, Chain);
  for (unsigned i = 0, e = RVLocs.size(); i != e; ++i) {
    CCValAssign &VA = RVLocs[i];
    assert(VA.isRegLoc() && "Can only return in registers!");
    SDValue Val = OutVals[i];

    // Both Alpha OSF/ELF and Windows NT ABIs require 32-bit integer return
    // values to be canonically sign-extended to 64 bits.
    if (shouldSignExtendI32(Outs[i].ArgVT, VA.getLocVT())) {
      Val = signExtendI32(DAG, dl, Val);
    } else {
      switch (VA.getLocInfo()) {
      default:
        llvm_unreachable("Unknown loc info!");
      case CCValAssign::Full:
        break;
      case CCValAssign::SExt:
        Val = DAG.getNode(ISD::SIGN_EXTEND, dl, VA.getLocVT(), Val);
        break;
      case CCValAssign::ZExt:
        Val = DAG.getNode(ISD::ZERO_EXTEND, dl, VA.getLocVT(), Val);
        break;
      case CCValAssign::AExt:
        Val = DAG.getNode(ISD::ANY_EXTEND, dl, VA.getLocVT(), Val);
        break;
      }
    }

    Chain = DAG.getCopyToReg(Chain, dl, VA.getLocReg(), Val, Glue);
    Glue = Chain.getValue(1);
    RetOps.push_back(DAG.getRegister(VA.getLocReg(), VA.getLocVT()));
  }

  RetOps[0] = Chain;
  if (Glue.getNode())
    RetOps.push_back(Glue);
  return DAG.getNode(AlphaISD::RET_FLAG, dl, MVT::Other, RetOps);
}

void AlphaTargetLowering::LowerVAARG(SDNode *N, SDValue &Chain,
                                      SDValue &DataPtr,
                                      SelectionDAG &DAG) const {
  Chain = N->getOperand(0);
  SDValue VAListP = N->getOperand(1);
  const Value *VAListS = cast<SrcValueSDNode>(N->getOperand(2))->getValue();
  SDLoc dl(N);

  // Alpha va_list on both OSF/ELF and Windows NT is { char *base; int offset; }.
  unsigned PointerBytes = has32BitPointers(DAG) ? 4 : 8;
  SDValue Base =
      loadPointer(DAG, dl, Chain, VAListP, MachinePointerInfo(VAListS));
  Chain = Base.getValue(1);

  SDValue OffsetP = DAG.getNode(ISD::ADD, dl, MVT::i64, VAListP,
                                DAG.getConstant(PointerBytes, dl, MVT::i64));
  SDValue Offset = DAG.getExtLoad(ISD::SEXTLOAD, dl, MVT::i64, Chain, OffsetP,
                                  MachinePointerInfo(VAListS, PointerBytes),
                                  MVT::i32);
  Chain = Offset.getValue(1);

  SDValue NextOffset = DAG.getNode(ISD::ADD, dl, MVT::i64, Offset,
                                   DAG.getConstant(8, dl, MVT::i64));
  Chain = DAG.getTruncStore(Chain, dl, NextOffset, OffsetP,
                            MachinePointerInfo(VAListS, PointerBytes),
                            MVT::i32);

  SDValue IntPtr = DAG.getNode(ISD::ADD, dl, MVT::i64, Base, Offset);
  DataPtr = IntPtr;
  if (N->getValueType(0).isFloatingPoint()) {
    SDValue FPPtr = DAG.getNode(ISD::SUB, dl, MVT::i64, IntPtr,
                                DAG.getConstant(8 * 6, dl, MVT::i64));
    SDValue InRegs = DAG.getSetCC(dl, MVT::i64, Offset,
                                  DAG.getConstant(8 * 6, dl, MVT::i64),
                                  ISD::SETULT);
    DataPtr = DAG.getNode(ISD::SELECT, dl, MVT::i64, InRegs, FPPtr, IntPtr);
  }
}

bool AlphaTargetLowering::hasInlineStackProbe(const MachineFunction &MF) const {
  if (!MF.getSubtarget().getTargetTriple().isOSWindows())
    return false;
  const Function &F = MF.getFunction();
  return F.hasFnAttribute("probe-stack") &&
         F.getFnAttribute("probe-stack").getValueAsString() == "inline-asm";
}

unsigned
AlphaTargetLowering::getStackProbeSize(const MachineFunction &MF) const {
  unsigned StackAlign =
      MF.getSubtarget().getFrameLowering()->getStackAlign().value();
  unsigned Size =
      MF.getFunction().getFnAttributeAsParsedInteger("stack-probe-size", 4096);
  Size = std::min(Size, 16384u) & ~(StackAlign - 1);
  return std::max(Size, StackAlign);
}

// NT grows a stack only through the guard page directly below its committed
// part, so an alloca must touch each page it skips before $30 moves past
// it, down to the new bottom.
SDValue AlphaTargetLowering::lowerDYNAMIC_STACKALLOC(SDValue Op,
                                                     SelectionDAG &DAG) const {
  MachineFunction &MF = DAG.getMachineFunction();
  if (!hasInlineStackProbe(MF))
    return SDValue();

  SDLoc DL(Op);
  EVT VT = Op.getValueType();
  SDValue Chain = Op.getOperand(0);
  SDValue Size = Op.getOperand(1);
  MaybeAlign Alignment =
      cast<ConstantSDNode>(Op.getOperand(2))->getMaybeAlignValue();

  SDValue NewSP = DAG.getCopyFromReg(Chain, DL, Alpha::R30, VT);
  Chain = NewSP.getValue(1);
  NewSP = DAG.getNode(ISD::SUB, DL, VT, NewSP, Size);
  if (Alignment &&
      *Alignment > MF.getSubtarget().getFrameLowering()->getStackAlign())
    NewSP = DAG.getNode(
        ISD::AND, DL, VT, NewSP,
        DAG.getSignedConstant(-static_cast<int64_t>(Alignment->value()), DL,
                              VT));
  Chain = DAG.getNode(AlphaISD::PROBED_ALLOCA, DL, MVT::Other, Chain, NewSP);
  return DAG.getMergeValues({NewSP, Chain}, DL);
}

// Probe the pages between $30 and NewSP, top to bottom, then set $30:
//
//   [MBB]   old = $30; lim = new + PS; cur = old - PS
//           beq (lim <u old), Last
//   [Loop]  stq $31, 0(cur); c = lim <u cur; cur -= PS; bne c, Loop
//   [Last]  beq (new <u old), Done
//   [Touch] stq $31, 0(new)
//   [Done]  $30 = new
//
// Every probe lies less than one page below the previous one (or below the old
// $30), and the page holding the new $30 is touched.
MachineBasicBlock *
AlphaTargetLowering::emitProbedAlloca(MachineInstr &MI,
                                      MachineBasicBlock *MBB) const {
  MachineFunction &MF = *MBB->getParent();
  const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();
  MachineRegisterInfo &MRI = MF.getRegInfo();
  const TargetRegisterClass *RC = &Alpha::GPRCRegClass;
  DebugLoc DL = MI.getDebugLoc();
  Register NewSP = MI.getOperand(0).getReg();
  int64_t ProbeSize = getStackProbeSize(MF);

  const BasicBlock *LLVMBB = MBB->getBasicBlock();
  MachineFunction::iterator InsertPt = std::next(MBB->getIterator());
  MachineBasicBlock *LoopMBB = MF.CreateMachineBasicBlock(LLVMBB);
  MachineBasicBlock *LastMBB = MF.CreateMachineBasicBlock(LLVMBB);
  MachineBasicBlock *TouchMBB = MF.CreateMachineBasicBlock(LLVMBB);
  MachineBasicBlock *DoneMBB = MF.CreateMachineBasicBlock(LLVMBB);
  MF.insert(InsertPt, LoopMBB);
  MF.insert(InsertPt, LastMBB);
  MF.insert(InsertPt, TouchMBB);
  MF.insert(InsertPt, DoneMBB);
  DoneMBB->splice(DoneMBB->begin(), MBB,
                  std::next(MachineBasicBlock::iterator(MI)), MBB->end());
  DoneMBB->transferSuccessorsAndUpdatePHIs(MBB);

  auto CondBranch = [&](MachineBasicBlock *From, unsigned Opc, Register Cond,
                        MachineBasicBlock *To) {
    BuildMI(From, DL, TII.get(Alpha::COND_BRANCH_I))
        .addImm(Opc)
        .addReg(Cond)
        .addMBB(To);
  };

  Register OldSP = MRI.createVirtualRegister(RC);
  Register Lim = MRI.createVirtualRegister(RC);
  Register Start = MRI.createVirtualRegister(RC);
  Register C0 = MRI.createVirtualRegister(RC);
  BuildMI(*MBB, MI, DL, TII.get(TargetOpcode::COPY), OldSP).addReg(Alpha::R30);
  BuildMI(*MBB, MI, DL, TII.get(Alpha::LDA), Lim)
      .addImm(ProbeSize)
      .addReg(NewSP);
  BuildMI(*MBB, MI, DL, TII.get(Alpha::LDA), Start)
      .addImm(-ProbeSize)
      .addReg(OldSP);
  BuildMI(*MBB, MI, DL, TII.get(Alpha::CMPULT), C0).addReg(Lim).addReg(OldSP);
  MI.eraseFromParent();
  CondBranch(MBB, Alpha::BEQ, C0, LastMBB);
  MBB->addSuccessor(LoopMBB);
  MBB->addSuccessor(LastMBB);

  Register Cur = MRI.createVirtualRegister(RC);
  Register Next = MRI.createVirtualRegister(RC);
  Register C = MRI.createVirtualRegister(RC);
  BuildMI(LoopMBB, DL, TII.get(TargetOpcode::PHI), Cur)
      .addReg(Start)
      .addMBB(MBB)
      .addReg(Next)
      .addMBB(LoopMBB);
  BuildMI(LoopMBB, DL, TII.get(Alpha::STQ))
      .addReg(Alpha::R31)
      .addImm(0)
      .addReg(Cur);
  BuildMI(LoopMBB, DL, TII.get(Alpha::CMPULT), C).addReg(Lim).addReg(Cur);
  BuildMI(LoopMBB, DL, TII.get(Alpha::LDA), Next)
      .addImm(-ProbeSize)
      .addReg(Cur);
  CondBranch(LoopMBB, Alpha::BNE, C, LoopMBB);
  LoopMBB->addSuccessor(LoopMBB);
  LoopMBB->addSuccessor(LastMBB);

  Register C2 = MRI.createVirtualRegister(RC);
  BuildMI(LastMBB, DL, TII.get(Alpha::CMPULT), C2).addReg(NewSP).addReg(OldSP);
  CondBranch(LastMBB, Alpha::BEQ, C2, DoneMBB);
  LastMBB->addSuccessor(TouchMBB);
  LastMBB->addSuccessor(DoneMBB);

  BuildMI(TouchMBB, DL, TII.get(Alpha::STQ))
      .addReg(Alpha::R31)
      .addImm(0)
      .addReg(NewSP);
  TouchMBB->addSuccessor(DoneMBB);

  BuildMI(*DoneMBB, DoneMBB->begin(), DL, TII.get(TargetOpcode::COPY),
          Alpha::R30)
      .addReg(NewSP);
  return DoneMBB;
}

/// LowerOperation - Provide custom lowering hooks for some operations.
///
SDValue AlphaTargetLowering::LowerOperation(SDValue Op,
                                            SelectionDAG &DAG) const {
  SDLoc dl(Op);
  switch (Op.getOpcode()) {
  default: llvm_unreachable("Wasn't expecting to be able to lower this!");
  case ISD::JumpTable: return LowerJumpTable(Op, DAG);
  case ISD::DYNAMIC_STACKALLOC:
    return lowerDYNAMIC_STACKALLOC(Op, DAG);

  case ISD::INTRINSIC_WO_CHAIN:
    if (SDValue V = lowerWinEHIntrinsic(Op.getNode(), DAG))
      return V;
    break;

  case ISD::SINT_TO_FP: {
    assert(Op.getOperand(0).getValueType() == MVT::i64 &&
           "Unhandled SINT_TO_FP type in custom expander!");
    SDValue LD;
    bool isDouble = Op.getValueType() == MVT::f64;
    LD = DAG.getNode(ISD::BITCAST, dl, MVT::f64, Op.getOperand(0));
    SDValue FP = DAG.getNode(isDouble?AlphaISD::CVTQT_:AlphaISD::CVTQS_, dl,
                               isDouble?MVT::f64:MVT::f32, LD);
    return FP;
  }
  case ISD::FP_TO_SINT: {
    bool isDouble = Op.getOperand(0).getValueType() == MVT::f64;
    SDValue src = Op.getOperand(0);

    if (!isDouble) //Promote
      src = DAG.getNode(ISD::FP_EXTEND, dl, MVT::f64, src);

    src = DAG.getNode(AlphaISD::CVTTQ_, dl, MVT::f64, src);

    return DAG.getNode(ISD::BITCAST, dl, MVT::i64, src);
  }
  case ISD::ConstantPool: {
    ConstantPoolSDNode *CP = cast<ConstantPoolSDNode>(Op);
    const Constant *C = CP->getConstVal();
    SDValue CPI = DAG.getTargetConstantPool(C, MVT::i64, CP->getAlign());
    // FIXME there isn't really any debug info here

    SDValue Hi = DAG.getNode(AlphaISD::GPRelHi,  dl, MVT::i64, CPI,
                               DAG.getGLOBAL_OFFSET_TABLE(MVT::i64));
    SDValue Lo = DAG.getNode(AlphaISD::GPRelLo, dl, MVT::i64, CPI, Hi);
    return Lo;
  }
  case ISD::GlobalTLSAddress: {
    GlobalAddressSDNode *GSDN = cast<GlobalAddressSDNode>(Op);
    const GlobalValue *GV = GSDN->getGlobal();
    MachineFunction &MF = DAG.getMachineFunction();
    if (!MF.getTarget().getTargetTriple().isOSBinFormatELF()) {
      DAG.getContext()->diagnose(DiagnosticInfoUnsupported(
          MF.getFunction(), "Alpha TLS is supported only for ELF",
          dl.getDebugLoc()));
      return DAG.getPOISON(MVT::i64);
    }

    TLSModel::Model Model = getTargetMachine().getTLSModel(GV);
    SDValue GA =
        DAG.getTargetGlobalAddress(GV, dl, MVT::i64, GSDN->getOffset());
    SDValue TP = DAG.getNode(AlphaISD::RDUNIQUE, dl, MVT::i64);
    if (Model == TLSModel::LocalExec) {
      SDValue Hi = DAG.getNode(AlphaISD::TPRelHi, dl, MVT::i64, GA, TP);
      return DAG.getNode(AlphaISD::TPRelLo, dl, MVT::i64, GA, Hi);
    }
    if (Model == TLSModel::InitialExec) {
      SDValue TPOff = DAG.getNode(AlphaISD::GOTTPRel, dl, MVT::i64, GA,
                                  DAG.getGLOBAL_OFFSET_TABLE(MVT::i64));
      return DAG.getNode(ISD::ADD, dl, MVT::i64, TP, TPOff);
    }

    DAG.getContext()->diagnose(DiagnosticInfoUnsupported(
        MF.getFunction(),
        "Alpha ELF general-dynamic and local-dynamic TLS are not supported",
        dl.getDebugLoc()));
    return DAG.getPOISON(MVT::i64);
  }
  case ISD::GlobalAddress: {
    GlobalAddressSDNode *GSDN = cast<GlobalAddressSDNode>(Op);
    const GlobalValue *GV = GSDN->getGlobal();
    bool IsCOFF = DAG.getMachineFunction().getTarget().getTargetTriple()
                      .isOSBinFormatCOFF();
    if (IsCOFF && GV->hasDLLImportStorageClass()) {
      SDValue ImpGA = DAG.getTargetGlobalAddress(GV, dl, MVT::i64, 0,
                                                 AlphaII::MO_DLLIMPORT);
      SDValue Hi = DAG.getNode(AlphaISD::GPRelHi, dl, MVT::i64, ImpGA,
                               DAG.getGLOBAL_OFFSET_TABLE(MVT::i64));
      SDValue ImpAddr = DAG.getNode(AlphaISD::GPRelLo, dl, MVT::i64, ImpGA, Hi);
      SDValue Ptr = loadPointer(DAG, dl, DAG.getEntryNode(), ImpAddr,
                                MachinePointerInfo::getGOT(
                                    DAG.getMachineFunction()));
      if (int64_t Offset = GSDN->getOffset())
        Ptr = DAG.getNode(ISD::ADD, dl, MVT::i64, Ptr,
                          DAG.getConstant(Offset, dl, MVT::i64));
      return Ptr;
    }
    SDValue GA = DAG.getTargetGlobalAddress(GV, dl, MVT::i64,
                                            GSDN->getOffset());
    if (IsCOFF || GV->hasLocalLinkage()) {
      SDValue Hi = DAG.getNode(AlphaISD::GPRelHi,  dl, MVT::i64, GA,
                                 DAG.getGLOBAL_OFFSET_TABLE(MVT::i64));
      SDValue Lo = DAG.getNode(AlphaISD::GPRelLo, dl, MVT::i64, GA, Hi);
      return Lo;
    } else
      return DAG.getNode(AlphaISD::RelLit, dl, MVT::i64, GA,
                         DAG.getGLOBAL_OFFSET_TABLE(MVT::i64));
  }
  case ISD::ExternalSymbol: {
    SDValue ES = DAG.getTargetExternalSymbol(
        cast<ExternalSymbolSDNode>(Op)->getSymbol(), MVT::i64);
    if (DAG.getMachineFunction().getTarget().getTargetTriple()
            .isOSBinFormatCOFF()) {
      SDValue Hi = DAG.getNode(AlphaISD::GPRelHi, dl, MVT::i64, ES,
                               DAG.getGLOBAL_OFFSET_TABLE(MVT::i64));
      return DAG.getNode(AlphaISD::GPRelLo, dl, MVT::i64, ES, Hi);
    }
    return DAG.getNode(AlphaISD::RelLit, dl, MVT::i64, ES,
                       DAG.getGLOBAL_OFFSET_TABLE(MVT::i64));
  }

  case ISD::UREM:
  case ISD::SREM:
    //Expand only on constant case
    if (Op.getOperand(1).getOpcode() == ISD::Constant) {
      EVT VT = Op.getNode()->getValueType(0);
      SmallVector<SDNode *, 4> Created;
      SDValue Tmp1 = Op.getNode()->getOpcode() == ISD::UREM ?
        BuildUDIV(Op.getNode(), DAG, false, false, Created) :
        BuildSDIV(Op.getNode(), DAG, false, false, Created);
      if (Tmp1) {
        Tmp1 = DAG.getNode(ISD::MUL, dl, VT, Tmp1, Op.getOperand(1));
        Tmp1 = DAG.getNode(ISD::SUB, dl, VT, Op.getOperand(0), Tmp1);
        return Tmp1;
      }
    }
    [[fallthrough]];
  case ISD::SDIV:
  case ISD::UDIV:
    if (Op.getValueType().isInteger()) {
      if (Op.getOperand(1).getOpcode() == ISD::Constant) {
        SmallVector<SDNode *, 4> Created;
        SDValue Tmp1 = Op.getOpcode() == ISD::SDIV
                           ? BuildSDIV(Op.getNode(), DAG, false, false, Created)
                           : BuildUDIV(Op.getNode(), DAG, false, false, Created);
        if (Tmp1)
          return Tmp1;
      }
      bool IsCOFF = DAG.getMachineFunction().getTarget().getTargetTriple()
                        .isOSBinFormatCOFF();
      const char *opstr = nullptr;
      switch (Op.getOpcode()) {
      case ISD::UREM:
        opstr = IsCOFF ? "_OtsRemainder64Unsigned" : "__remqu";
        break;
      case ISD::SREM:
        opstr = IsCOFF ? "_OtsRemainder64" : "__remq";
        break;
      case ISD::UDIV:
        opstr = IsCOFF ? "_OtsDivide64Unsigned" : "__divqu";
        break;
      case ISD::SDIV:
        opstr = IsCOFF ? "_OtsDivide64" : "__divq";
        break;
      }
      SDValue Tmp1 = Op.getOperand(0),
        Tmp2 = Op.getOperand(1),
        Addr = DAG.getExternalSymbol(opstr, MVT::i64);
      return DAG.getNode(AlphaISD::DivCall, dl, MVT::i64, Addr, Tmp1, Tmp2);
    }
    break;

  case ISD::VAARG: {
    SDValue Chain, DataPtr;
    LowerVAARG(Op.getNode(), Chain, DataPtr, DAG);
    return DAG.getLoad(Op.getValueType(), dl, Chain, DataPtr,
                       MachinePointerInfo());
  }
  case ISD::VACOPY: {
    SDValue Chain = Op.getOperand(0);
    SDValue DestP = Op.getOperand(1);
    SDValue SrcP = Op.getOperand(2);
    const Value *DestS = cast<SrcValueSDNode>(Op.getOperand(3))->getValue();
    const Value *SrcS = cast<SrcValueSDNode>(Op.getOperand(4))->getValue();

    unsigned PointerBytes = has32BitPointers(DAG) ? 4 : 8;
    SDValue BaseVal =
        loadPointer(DAG, dl, Chain, SrcP, MachinePointerInfo(SrcS));
    SDValue StoreBase = storePointer(DAG, dl, BaseVal.getValue(1), BaseVal,
                                     DestP, MachinePointerInfo(DestS));

    SDValue SrcOffP = DAG.getNode(ISD::ADD, dl, MVT::i64, SrcP,
                                  DAG.getConstant(PointerBytes, dl, MVT::i64));
    SDValue DstOffP = DAG.getNode(ISD::ADD, dl, MVT::i64, DestP,
                                  DAG.getConstant(PointerBytes, dl, MVT::i64));
    SDValue OffVal = DAG.getExtLoad(
        ISD::SEXTLOAD, dl, MVT::i64, StoreBase, SrcOffP,
        MachinePointerInfo(SrcS, PointerBytes), MVT::i32);
    return DAG.getTruncStore(OffVal.getValue(1), dl, OffVal, DstOffP,
                             MachinePointerInfo(DestS, PointerBytes), MVT::i32);
  }
  case ISD::VASTART: {
    MachineFunction &MF = DAG.getMachineFunction();
    AlphaMachineFunctionInfo *FuncInfo = MF.getInfo<AlphaMachineFunctionInfo>();

    SDValue Chain = Op.getOperand(0);
    SDValue VAListP = Op.getOperand(1);
    const Value *VAListS = cast<SrcValueSDNode>(Op.getOperand(2))->getValue();

    // Both OSF/ELF and Windows NT Alpha va_list are { char *base; int offset; }.
    SDValue FR = DAG.getFrameIndex(FuncInfo->getVarArgsBase(), MVT::i64);
    SDValue BaseStore =
        storePointer(DAG, dl, Chain, FR, VAListP, MachinePointerInfo(VAListS));
    unsigned PointerBytes = has32BitPointers(DAG) ? 4 : 8;
    SDValue OffsetP = DAG.getNode(ISD::ADD, dl, MVT::i64, VAListP,
                                  DAG.getConstant(PointerBytes, dl, MVT::i64));
    return DAG.getTruncStore(
        BaseStore, dl,
        DAG.getConstant(FuncInfo->getVarArgsOffset(), dl, MVT::i64), OffsetP,
        MachinePointerInfo(VAListS, PointerBytes), MVT::i32);
  }
  case ISD::RETURNADDR: {
    if (Op.getConstantOperandVal(0) != 0)
      return DAG.getConstant(0, dl, MVT::i64);
    DAG.getMachineFunction().getFrameInfo().setReturnAddressIsTaken(true);
    return DAG.getNode(AlphaISD::GlobalRetAddr, dl, MVT::i64);
  }
  case ISD::FRAMEADDR: {
    MachineFunction &MF = DAG.getMachineFunction();
    MF.getFrameInfo().setFrameAddressIsTaken(true);
    if (Op.getConstantOperandVal(0) != 0)
      return DAG.getConstant(0, dl, MVT::i64);
    if (isWindowsAlpha(DAG)) {
      // Return the unaligned establisher frame (incoming $30 = CFA) for
      // _local_unwind / llvm.frameaddress(0). Using a fixed object distinct
      // from WinEHLocalAddressFI ensures it resolves from $15 even in
      // realigned frames.
      auto *FuncInfo = MF.getInfo<AlphaMachineFunctionInfo>();
      int FI = FuncInfo->getWinEHFrameAddrFI();
      if (FI == INT_MAX) {
        FI = MF.getFrameInfo().CreateFixedObject(8, 0, /*IsImmutable=*/true);
        FuncInfo->setWinEHFrameAddrFI(FI);
      }
      return DAG.getFrameIndex(FI, MVT::i64);
    }
    return DAG.getCopyFromReg(DAG.getEntryNode(), dl, Alpha::R15, MVT::i64);
  }
  }

  return SDValue();
}

/// Windows SEH frame recovery. llvm.localaddress is the frame's incoming $30:
/// the address of a fixed object at offset 0, which frame index elimination
/// resolves from $30 or $15 in the parent and from $15 in a funclet, where
/// $15 is the parent's frame. The NT dispatcher hands an SEH filter the
/// parent's establisher frame, which is that same incoming $30, so
/// llvm.eh.recoverfp returns it unchanged.
SDValue AlphaTargetLowering::lowerWinEHIntrinsic(SDNode *N,
                                                 SelectionDAG &DAG) const {
  if (!DAG.getSubtarget().getTargetTriple().isOSWindows())
    return SDValue();
  SDLoc dl(N);
  switch (N->getConstantOperandVal(0)) {
  case Intrinsic::localaddress: {
    MachineFunction &MF = DAG.getMachineFunction();
    auto *FuncInfo = MF.getInfo<AlphaMachineFunctionInfo>();
    int FI = FuncInfo->getWinEHLocalAddressFI();
    if (FI == INT_MAX) {
      FI = MF.getFrameInfo().CreateFixedObject(8, 0, /*IsImmutable=*/true);
      FuncInfo->setWinEHLocalAddressFI(FI);
    }
    SDValue Addr = DAG.getFrameIndex(FI, MVT::i64);
    return N->getValueType(0) == MVT::i64
               ? Addr
               : DAG.getNode(ISD::TRUNCATE, dl, N->getValueType(0), Addr);
  }
  case Intrinsic::eh_recoverfp: {
    // A filter receives its parent's establisher frame, the parent's incoming
    // $30. The parent's llvm.localaddress is that frame rounded down to the
    // parent's frame alignment (AlphaFrameLowering, isRealigned), a mask the
    // parent publishes as $parent_frame_mask.
    SDValue EstablisherFrame = N->getOperand(2);
    auto *GSD = dyn_cast<GlobalAddressSDNode>(N->getOperand(1));
    auto *Fn = dyn_cast_or_null<Function>(GSD ? GSD->getGlobal() : nullptr);
    if (!Fn || !Fn->hasPersonalityFn() ||
        classifyEHPersonality(Fn->getPersonalityFn()) !=
            EHPersonality::MSVC_TableSEH)
      return EstablisherFrame;
    MCSymbol *MaskSym = getAlphaParentFrameMaskSymbol(
        DAG.getMachineFunction().getContext(),
        GlobalValue::dropLLVMManglingEscape(Fn->getName()));
    SDValue Mask = DAG.getNode(ISD::LOCAL_RECOVER, dl, MVT::i64,
                               DAG.getMCSymbol(MaskSym, MVT::i64));
    EVT VT = N->getValueType(0);
    SDValue Frame = VT == MVT::i64 ? EstablisherFrame
                                   : DAG.getNode(ISD::ANY_EXTEND, dl, MVT::i64,
                                                 EstablisherFrame);
    SDValue Addr = DAG.getNode(ISD::AND, dl, MVT::i64, Frame, Mask);
    return VT == MVT::i64 ? Addr : DAG.getNode(ISD::TRUNCATE, dl, VT, Addr);
  }
  default:
    return SDValue();
  }
}

void AlphaTargetLowering::ReplaceNodeResults(SDNode *N,
                                             SmallVectorImpl<SDValue>&Results,
                                             SelectionDAG &DAG) const {
  SDLoc dl(N);
  if (N->getOpcode() == ISD::INTRINSIC_WO_CHAIN) {
    if (SDValue V = lowerWinEHIntrinsic(N, DAG))
      Results.push_back(V);
    return;
  }
  assert(N->getValueType(0) == MVT::i32 &&
         N->getOpcode() == ISD::VAARG &&
         "Unknown node to custom promote!");

  SDValue Chain, DataPtr;
  LowerVAARG(N, Chain, DataPtr, DAG);
  SDValue Res = DAG.getLoad(N->getValueType(0), dl, Chain, DataPtr,
                            MachinePointerInfo());
  Results.push_back(Res);
  Results.push_back(SDValue(Res.getNode(), 1));
}


//Inline Asm

/// getConstraintType - Given a constraint letter, return the type of
/// constraint it is for this target.
AlphaTargetLowering::ConstraintType
AlphaTargetLowering::getConstraintType(StringRef Constraint) const {
  if (Constraint.size() == 1) {
    switch (Constraint[0]) {
    default: break;
    case 'f':
    case 'r':
      return C_RegisterClass;
    }
  }
  return TargetLowering::getConstraintType(Constraint);
}

/// Examine constraint type and operand type and determine a weight value.
/// This object must already have been set up with the operand type
/// and the current alternative constraint selected.
TargetLowering::ConstraintWeight
AlphaTargetLowering::getSingleConstraintMatchWeight(
    AsmOperandInfo &info, const char *constraint) const {
  ConstraintWeight weight = CW_Invalid;
  Value *CallOperandVal = info.CallOperandVal;
    // If we don't have a value, we can't do a match,
    // but allow it at the lowest weight.
  if (CallOperandVal == NULL)
    return CW_Default;
  // Look at the constraint type.
  switch (*constraint) {
  default:
    weight = TargetLowering::getSingleConstraintMatchWeight(info, constraint);
    break;
  case 'f':
    weight = CW_Register;
    break;
  }
  return weight;
}

/// Given a register class constraint, like 'r', if this corresponds directly
/// to an LLVM register class, return a register of 0 and the register class
/// pointer.
std::pair<unsigned, const TargetRegisterClass*> AlphaTargetLowering::
getRegForInlineAsmConstraint(const TargetRegisterInfo *TRI,
                             StringRef Constraint, MVT VT) const
{
  if (Constraint.size() == 1) {
    switch (Constraint[0]) {
    case 'r':
      return std::make_pair(0U, &Alpha::GPRCRegClass);
    case 'f':
      return VT == MVT::f64 ? std::make_pair(0U, &Alpha::F8RCRegClass) :
	std::make_pair(0U, &Alpha::F4RCRegClass);
    }
  }
  return TargetLowering::getRegForInlineAsmConstraint(TRI, Constraint, VT);
}

//===----------------------------------------------------------------------===//
//  Other Lowering Code
//===----------------------------------------------------------------------===//

MachineBasicBlock *
AlphaTargetLowering::EmitInstrWithCustomInserter(MachineInstr &MI,
                                                 MachineBasicBlock *BB) const {
  if (MI.getOpcode() == Alpha::PROBED_ALLOCA_NT)
    return emitProbedAlloca(MI, BB);
  const TargetInstrInfo *TII = BB->getParent()->getSubtarget().getInstrInfo();
  assert((MI.getOpcode() == Alpha::CAS32 ||
          MI.getOpcode() == Alpha::CAS64 ||
          MI.getOpcode() == Alpha::LAS32 ||
          MI.getOpcode() == Alpha::LAS64 ||
          MI.getOpcode() == Alpha::SWAP32 ||
          MI.getOpcode() == Alpha::SWAP64) &&
         "Unexpected instr type to insert");

  bool is32 = MI.getOpcode() == Alpha::CAS32 ||
              MI.getOpcode() == Alpha::LAS32 ||
              MI.getOpcode() == Alpha::SWAP32;
  bool isCAS =
      MI.getOpcode() == Alpha::CAS32 || MI.getOpcode() == Alpha::CAS64;

  const BasicBlock *LLVM_BB = BB->getBasicBlock();
  DebugLoc dl = MI.getDebugLoc();
  MachineFunction::iterator It = std::next(BB->getIterator());

  MachineBasicBlock *thisMBB = BB;
  MachineFunction *F = BB->getParent();
  MachineRegisterInfo &MRI = F->getRegInfo();
  const TargetRegisterClass *RC = &Alpha::GPRCRegClass;

  MachineBasicBlock *llscMBB = F->CreateMachineBasicBlock(LLVM_BB);
  MachineBasicBlock *scMBB =
      isCAS ? F->CreateMachineBasicBlock(LLVM_BB) : nullptr;
  MachineBasicBlock *sinkMBB = F->CreateMachineBasicBlock(LLVM_BB);

  F->insert(It, llscMBB);
  if (scMBB)
    F->insert(It, scMBB);
  F->insert(It, sinkMBB);

  sinkMBB->splice(sinkMBB->begin(), thisMBB, std::next(MI.getIterator()),
                  thisMBB->end());
  sinkMBB->transferSuccessorsAndUpdatePHIs(thisMBB);

  Register reg_res = MI.getOperand(0).getReg();
  Register reg_ptr = MI.getOperand(1).getReg();
  Register reg_v2 = MI.getOperand(2).getReg();

  Register reg_cmp_val = reg_v2;
  if (isCAS && is32) {
    // LDL_L sign-extends the 32-bit loaded value to 64 bits; sign-extend the
    // expected value so CMPEQ compares canonical 64-bit representations.
    reg_cmp_val = MRI.createVirtualRegister(RC);
    BuildMI(*thisMBB, MI, dl, TII->get(Alpha::ADDLi), reg_cmp_val)
        .addReg(reg_v2)
        .addImm(0);
  }
  thisMBB->addSuccessor(llscMBB);

  BuildMI(llscMBB, dl, TII->get(is32 ? Alpha::LDL_L : Alpha::LDQ_L), reg_res)
      .addImm(0)
      .addReg(reg_ptr);

  MachineBasicBlock *storeMBB = llscMBB;
  Register reg_store_in = MRI.createVirtualRegister(RC);
  switch (MI.getOpcode()) {
  case Alpha::CAS32:
  case Alpha::CAS64: {
    Register reg_cmp = MRI.createVirtualRegister(RC);
    BuildMI(llscMBB, dl, TII->get(Alpha::CMPEQ), reg_cmp)
        .addReg(reg_cmp_val)
        .addReg(reg_res);
    BuildMI(llscMBB, dl, TII->get(Alpha::COND_BRANCH_I))
        .addImm(Alpha::BEQ)
        .addReg(reg_cmp)
        .addMBB(sinkMBB);
    llscMBB->addSuccessor(scMBB);
    llscMBB->addSuccessor(sinkMBB);

    storeMBB = scMBB;
    BuildMI(scMBB, dl, TII->get(Alpha::BISr), reg_store_in)
        .addReg(Alpha::R31)
        .addReg(MI.getOperand(3).getReg());
    break;
  }
  case Alpha::LAS32:
  case Alpha::LAS64: {
    BuildMI(llscMBB, dl, TII->get(is32 ? Alpha::ADDLr : Alpha::ADDQr),
            reg_store_in)
        .addReg(reg_res)
        .addReg(reg_v2);
    break;
  }
  case Alpha::SWAP32:
  case Alpha::SWAP64: {
    BuildMI(llscMBB, dl, TII->get(Alpha::BISr), reg_store_in)
        .addReg(reg_v2)
        .addReg(reg_v2);
    break;
  }
  }

  Register reg_ok = MRI.createVirtualRegister(RC);
  BuildMI(storeMBB, dl, TII->get(is32 ? Alpha::STL_C : Alpha::STQ_C), reg_ok)
      .addReg(reg_store_in)
      .addImm(0)
      .addReg(reg_ptr);
  BuildMI(storeMBB, dl, TII->get(Alpha::COND_BRANCH_I))
      .addImm(Alpha::BEQ)
      .addReg(reg_ok)
      .addMBB(llscMBB);
  storeMBB->addSuccessor(llscMBB);
  storeMBB->addSuccessor(sinkMBB);

  MI.eraseFromParent();
  return sinkMBB;
}

TargetLowering::AtomicExpansionKind
AlphaTargetLowering::shouldExpandAtomicRMWInIR(
    const AtomicRMWInst *AI) const {
  unsigned Size = AI->getType()->getPrimitiveSizeInBits();
  if ((Size == 32 || Size == 64) &&
      (AI->getOperation() == AtomicRMWInst::Add ||
       AI->getOperation() == AtomicRMWInst::Xchg))
    return AtomicExpansionKind::None;
  return AtomicExpansionKind::CmpXChg;
}

bool
AlphaTargetLowering::isOffsetFoldingLegal(const GlobalAddressSDNode *GA) const {
  // The Alpha target isn't yet aware of offsets.
  return false;
}

TargetLowering::FPImmAction
AlphaTargetLowering::getFPImmAction(const APFloat &Imm, EVT VT,
                                    bool ForCodeSize) const {
  if (VT != MVT::f32 && VT != MVT::f64)
    return FPImmAction::ConstantPool;
  // +0.0   F31
  // +0.0f  F31
  // -0.0  -F31
  // -0.0f -F31
  return Imm.isZero() || Imm.isNegZero() ? FPImmAction::Legal
                                         : FPImmAction::ConstantPool;
}
