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
#include "AlphaSubtarget.h"
#include "AlphaTargetMachine.h"
#include "llvm/ADT/FloatingPointMode.h"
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
#include "llvm/Support/MathExtras.h"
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

static SDValue lowerCOFFAddress(SDValue Sym, const SDLoc &DL,
                                SelectionDAG &DAG,
                                const AlphaSubtarget &STI) {
  SDValue Zero = DAG.getRegister(Alpha::R31, MVT::i64);
  if (STI.isAlpha32()) {
    // Windows NT Alpha32 32-bit canonical sign-extended address materialization:
    //   ldah $r, sym($31)  (IMAGE_REL_ALPHA_REFHI + PAIR)
    //   lda  $r, sym($r)   (IMAGE_REL_ALPHA_REFLO)
    SDValue Hi = DAG.getNode(AlphaISD::GPRelHi, DL, MVT::i64, Sym, Zero);
    return DAG.getNode(AlphaISD::GPRelLo, DL, MVT::i64, Sym, Hi);
  }
  // Alpha64 COFF 48-bit address materialization:
  //   lda  $r, sym($31) !refq3
  //   sll  $r, 32, $r
  //   ldah $r, sym($r)  !refq2
  //   lda  $r, sym($r)  !refq1
  SDValue Q3 = DAG.getNode(AlphaISD::RefQ3, DL, MVT::i64, Sym, Zero);
  SDValue Sh = DAG.getNode(ISD::SHL, DL, MVT::i64, Q3,
                           DAG.getConstant(32, DL, MVT::i64));
  SDValue Q2 = DAG.getNode(AlphaISD::RefQ2, DL, MVT::i64, Sym, Sh);
  return DAG.getNode(AlphaISD::RefQ1, DL, MVT::i64, Sym, Q2);
}

AlphaTargetLowering::AlphaTargetLowering(const TargetMachine &TM,
                                         const AlphaSubtarget &STI)
    : TargetLowering(TM, STI), Subtarget(STI) {
  // Set up the TargetLowering object.
  setBooleanContents(ZeroOrOneBooleanContent);
  setBooleanVectorContents(ZeroOrOneBooleanContent);

  addRegisterClass(MVT::i64, &Alpha::GPRCRegClass);
  addRegisterClass(MVT::f64, &Alpha::F8RCRegClass);
  addRegisterClass(MVT::f32, &Alpha::F4RCRegClass);
  // 64-bit packed integer SIMD types (prevents RetCC_Alpha overflow on vector
  // returns and enables hardware MVI instructions under +max).
  addRegisterClass(MVT::v8i8, &Alpha::V64RCRegClass);
  addRegisterClass(MVT::v4i16, &Alpha::V64RCRegClass);

  for (MVT VecVT : {MVT::v8i8, MVT::v4i16}) {
    setOperationAction(ISD::ADD, VecVT, Expand);
    setOperationAction(ISD::SUB, VecVT, Expand);
    setOperationAction(ISD::MUL, VecVT, Expand);
    setOperationAction(ISD::SDIV, VecVT, Expand);
    setOperationAction(ISD::UDIV, VecVT, Expand);
    setOperationAction(ISD::SREM, VecVT, Expand);
    setOperationAction(ISD::UREM, VecVT, Expand);
    setOperationAction(ISD::SDIVREM, VecVT, Expand);
    setOperationAction(ISD::UDIVREM, VecVT, Expand);
    setOperationAction(ISD::SHL, VecVT, Expand);
    setOperationAction(ISD::SRL, VecVT, Expand);
    setOperationAction(ISD::SRA, VecVT, Expand);
    setOperationAction(ISD::SHL_PARTS, VecVT, Expand);
    setOperationAction(ISD::SRL_PARTS, VecVT, Expand);
    setOperationAction(ISD::SRA_PARTS, VecVT, Expand);
    setOperationAction(ISD::ROTL, VecVT, Expand);
    setOperationAction(ISD::ROTR, VecVT, Expand);
    setOperationAction(ISD::AND, VecVT, Promote);
    AddPromotedToType(ISD::AND, VecVT, MVT::i64);
    setOperationAction(ISD::OR, VecVT, Promote);
    AddPromotedToType(ISD::OR, VecVT, MVT::i64);
    setOperationAction(ISD::XOR, VecVT, Promote);
    AddPromotedToType(ISD::XOR, VecVT, MVT::i64);
    setOperationAction(ISD::SETCC, VecVT, Expand);
    setOperationAction(ISD::SELECT, VecVT, Expand);
    setOperationAction(ISD::SELECT_CC, VecVT, Expand);
    setOperationAction(ISD::VSELECT, VecVT, Expand);
    setOperationAction(ISD::BUILD_VECTOR, VecVT, Expand);
    setOperationAction(ISD::VECTOR_SHUFFLE, VecVT, Expand);
    setOperationAction(ISD::EXTRACT_VECTOR_ELT, VecVT, Expand);
    setOperationAction(ISD::INSERT_VECTOR_ELT, VecVT, Expand);
    setOperationAction(ISD::SCALAR_TO_VECTOR, VecVT, Expand);
    setOperationAction(ISD::CONCAT_VECTORS, VecVT, Expand);
    setOperationAction(ISD::EXTRACT_SUBVECTOR, VecVT, Expand);
    setOperationAction(ISD::INSERT_SUBVECTOR, VecVT, Expand);
    setOperationAction(ISD::SPLAT_VECTOR, VecVT, Expand);
    setOperationAction(ISD::SIGN_EXTEND, VecVT, Expand);
    setOperationAction(ISD::ZERO_EXTEND, VecVT, Expand);
    setOperationAction(ISD::ANY_EXTEND, VecVT, Expand);
    setOperationAction(ISD::ANY_EXTEND_VECTOR_INREG, VecVT, Expand);
    setOperationAction(ISD::SIGN_EXTEND_VECTOR_INREG, VecVT, Expand);
    setOperationAction(ISD::ZERO_EXTEND_VECTOR_INREG, VecVT, Expand);
    setOperationAction(ISD::TRUNCATE, VecVT, Expand);
    setOperationAction(ISD::SINT_TO_FP, VecVT, Expand);
    setOperationAction(ISD::UINT_TO_FP, VecVT, Expand);
    setOperationAction(ISD::FP_TO_SINT, VecVT, Expand);
    setOperationAction(ISD::FP_TO_UINT, VecVT, Expand);
    setOperationAction(ISD::CTPOP, VecVT, Expand);
    setOperationAction(ISD::CTLZ, VecVT, Expand);
    setOperationAction(ISD::CTTZ, VecVT, Expand);
    setOperationAction(ISD::CTLZ_ZERO_POISON, VecVT, Expand);
    setOperationAction(ISD::CTTZ_ZERO_POISON, VecVT, Expand);
    setOperationAction(ISD::BSWAP, VecVT, Expand);
    setOperationAction(ISD::BITREVERSE, VecVT, Expand);
    setOperationAction(ISD::ABS, VecVT, Expand);
    setOperationAction(ISD::ABDS, VecVT, Expand);
    setOperationAction(ISD::ABDU, VecVT, Expand);
    setOperationAction(ISD::MULHS, VecVT, Expand);
    setOperationAction(ISD::MULHU, VecVT, Expand);
    setOperationAction(ISD::SMUL_LOHI, VecVT, Expand);
    setOperationAction(ISD::UMUL_LOHI, VecVT, Expand);
    setOperationAction(ISD::SADDO, VecVT, Expand);
    setOperationAction(ISD::SSUBO, VecVT, Expand);
    setOperationAction(ISD::UADDO, VecVT, Expand);
    setOperationAction(ISD::USUBO, VecVT, Expand);
    setOperationAction(ISD::SMULO, VecVT, Expand);
    setOperationAction(ISD::UMULO, VecVT, Expand);
    setOperationAction(ISD::SADDSAT, VecVT, Expand);
    setOperationAction(ISD::UADDSAT, VecVT, Expand);
    setOperationAction(ISD::SSUBSAT, VecVT, Expand);
    setOperationAction(ISD::USUBSAT, VecVT, Expand);
    setOperationAction(ISD::AVGFLOORS, VecVT, Expand);
    setOperationAction(ISD::AVGFLOORU, VecVT, Expand);
    setOperationAction(ISD::AVGCEILS, VecVT, Expand);
    setOperationAction(ISD::AVGCEILU, VecVT, Expand);
    setOperationAction(ISD::FSHL, VecVT, Expand);
    setOperationAction(ISD::FSHR, VecVT, Expand);
    setOperationAction(ISD::VECREDUCE_ADD, VecVT, Expand);
    setOperationAction(ISD::VECREDUCE_MUL, VecVT, Expand);
    setOperationAction(ISD::VECREDUCE_AND, VecVT, Expand);
    setOperationAction(ISD::VECREDUCE_OR, VecVT, Expand);
    setOperationAction(ISD::VECREDUCE_XOR, VecVT, Expand);
    setOperationAction(ISD::VECREDUCE_SMAX, VecVT, Expand);
    setOperationAction(ISD::VECREDUCE_SMIN, VecVT, Expand);
    setOperationAction(ISD::VECREDUCE_UMAX, VecVT, Expand);
    setOperationAction(ISD::VECREDUCE_UMIN, VecVT, Expand);
    setOperationAction(ISD::VECTOR_REVERSE, VecVT, Expand);
    setOperationAction(ISD::VECTOR_INTERLEAVE, VecVT, Expand);
    setOperationAction(ISD::VECTOR_DEINTERLEAVE, VecVT, Expand);
    setOperationAction(ISD::VECTOR_SPLICE_LEFT, VecVT, Expand);
    setOperationAction(ISD::VECTOR_SPLICE_RIGHT, VecVT, Expand);
    setOperationAction(ISD::STEP_VECTOR, VecVT, Expand);
    setOperationAction(ISD::VECTOR_REPEAT, VecVT, Expand);
    setOperationAction(ISD::SPLAT_VECTOR_PARTS, VecVT, Expand);
    setOperationAction(ISD::MLOAD, VecVT, Expand);
    setOperationAction(ISD::MGATHER, VecVT, Expand);
    setOperationAction(ISD::MSCATTER, VecVT, Expand);
    setOperationAction(ISD::PARTIAL_REDUCE_SMLA, VecVT, Expand);
    setOperationAction(ISD::PARTIAL_REDUCE_UMLA, VecVT, Expand);
    setOperationAction(ISD::PARTIAL_REDUCE_SUMLA, VecVT, Expand);
    setOperationAction(ISD::PARTIAL_REDUCE_FMLA, VecVT, Expand);
    setOperationAction(ISD::SMIN, VecVT, STI.hasMAX() ? Legal : Expand);
    setOperationAction(ISD::SMAX, VecVT, STI.hasMAX() ? Legal : Expand);
    setOperationAction(ISD::UMIN, VecVT, STI.hasMAX() ? Legal : Expand);
    setOperationAction(ISD::UMAX, VecVT, STI.hasMAX() ? Legal : Expand);
    setOperationAction(ISD::BITCAST, VecVT, STI.hasFIX() ? Legal : Custom);
    setOperationAction(ISD::LOAD, VecVT, Legal);
    setOperationAction(ISD::STORE, VecVT, Legal);
    for (MVT InnerVT : MVT::fixedlen_vector_valuetypes()) {
      if (InnerVT != VecVT)
        setTruncStoreAction(VecVT, InnerVT, Expand);
      setLoadExtAction(ISD::EXTLOAD,  VecVT, InnerVT, Expand);
      setLoadExtAction(ISD::ZEXTLOAD, VecVT, InnerVT, Expand);
      setLoadExtAction(ISD::SEXTLOAD, VecVT, InnerVT, Expand);
    }
    setTruncStoreAction(VecVT, VecVT, Legal);
  }
  for (MVT InnerVT : MVT::integer_fixedlen_vector_valuetypes())
    setOperationAction(ISD::SIGN_EXTEND_INREG, InnerVT, Expand);

  // We want to custom lower some of our intrinsics.
  setOperationAction(ISD::INTRINSIC_WO_CHAIN, MVT::Other, Custom);
  // llvm.localaddress and llvm.eh.recoverfp for Windows SEH.
  if (STI.getTargetTriple().isOSWindows()) {
    setOperationAction(ISD::INTRINSIC_WO_CHAIN, MVT::i64, Custom);
    if (STI.isAlpha32())
      setOperationAction(ISD::INTRINSIC_WO_CHAIN, MVT::i32, Custom);
  }

  setLoadExtAction(ISD::EXTLOAD, MVT::i64, MVT::i1, Promote);
  setLoadExtAction(ISD::EXTLOAD, MVT::f64, MVT::f32, Expand);
  setLoadExtAction(ISD::EXTLOAD, MVT::f32, MVT::f16, Expand);
  setLoadExtAction(ISD::EXTLOAD, MVT::f64, MVT::f16, Expand);
  setLoadExtAction(ISD::EXTLOAD, MVT::f32, MVT::bf16, Expand);
  setLoadExtAction(ISD::EXTLOAD, MVT::f64, MVT::bf16, Expand);

  setLoadExtAction(ISD::ZEXTLOAD, MVT::i64, MVT::i1, Promote);
  setLoadExtAction(ISD::ZEXTLOAD, MVT::i64, MVT::i32, Expand);

  setLoadExtAction(ISD::SEXTLOAD, MVT::i64, MVT::i1, Promote);
  if (STI.hasBWX()) {
    setLoadExtAction(ISD::SEXTLOAD, MVT::i64, MVT::i8, Expand);
    setLoadExtAction(ISD::SEXTLOAD, MVT::i64, MVT::i16, Expand);
  } else {
    // Non-BWX CPUs (21064/21164) must emulate byte/word accesses with
    // ldq_u / ext* / ins* / msk* / stq_u.
    setLoadExtAction(ISD::EXTLOAD,  MVT::i64, MVT::i8,  Custom);
    setLoadExtAction(ISD::ZEXTLOAD, MVT::i64, MVT::i8,  Custom);
    setLoadExtAction(ISD::SEXTLOAD, MVT::i64, MVT::i8,  Custom);
    setLoadExtAction(ISD::EXTLOAD,  MVT::i64, MVT::i16, Custom);
    setLoadExtAction(ISD::ZEXTLOAD, MVT::i64, MVT::i16, Custom);
    setLoadExtAction(ISD::SEXTLOAD, MVT::i64, MVT::i16, Custom);
    setTruncStoreAction(MVT::i64, MVT::i8,  Custom);
    setTruncStoreAction(MVT::i64, MVT::i16, Custom);
  }

  setTruncStoreAction(MVT::f64, MVT::f32, Expand);
  setTruncStoreAction(MVT::f32, MVT::f16, Expand);
  setTruncStoreAction(MVT::f64, MVT::f16, Expand);
  setTruncStoreAction(MVT::f32, MVT::bf16, Expand);
  setTruncStoreAction(MVT::f64, MVT::bf16, Expand);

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

  setOperationAction(ISD::FREM, MVT::f32, LibCall);
  setOperationAction(ISD::FREM, MVT::f64, LibCall);

  // Alpha has no hardware f16/bf16 conversions; expand/libcall them cleanly
  // without introducing illegal i32 nodes after type legalization.
  setOperationAction(ISD::FP16_TO_FP, MVT::f32, Expand);
  setOperationAction(ISD::FP_TO_FP16, MVT::f32, Expand);
  setOperationAction(ISD::FP16_TO_FP, MVT::f64, Expand);
  setOperationAction(ISD::FP_TO_FP16, MVT::f64, Expand);
  setOperationAction(ISD::BF16_TO_FP, MVT::f32, Custom);
  setOperationAction(ISD::BF16_TO_FP, MVT::f64, Custom);
  setOperationAction(ISD::FP_TO_BF16, MVT::f32, LibCall);
  setOperationAction(ISD::FP_TO_BF16, MVT::f64, LibCall);

  // Alpha only has i64 GPRs, so LegalizeDAG's default expandIS_FPCLASS for f32
  // (emitted e.g. by expandFMINIMUM_FMAXIMUM after type legalization) would
  // introduce illegal i32 bitcast/setcc nodes. Lower f32 IS_FPCLASS in i64.
  setOperationAction(ISD::IS_FPCLASS, MVT::f32, Custom);

  setOperationAction(ISD::UINT_TO_FP, MVT::i64, Expand);
  setOperationAction(ISD::SINT_TO_FP, MVT::i64, Custom);
  setOperationAction(ISD::FP_TO_UINT, MVT::i64, Custom);
  setOperationAction(ISD::FP_TO_SINT, MVT::i64, Custom);

  if (STI.hasCT()) {
    setOperationAction(ISD::CTPOP, MVT::i64, Legal);
    setOperationAction(ISD::CTTZ, MVT::i64, Legal);
    setOperationAction(ISD::CTLZ, MVT::i64, Legal);
    setOperationAction(ISD::CTTZ_ZERO_POISON, MVT::i64, Legal);
    setOperationAction(ISD::CTLZ_ZERO_POISON, MVT::i64, Legal);
  } else {
    setOperationAction(ISD::CTPOP, MVT::i64, Expand);
    setOperationAction(ISD::CTTZ, MVT::i64, Expand);
    setOperationAction(ISD::CTLZ, MVT::i64, Expand);
    setOperationAction(ISD::CTTZ_ZERO_POISON, MVT::i64, Expand);
    setOperationAction(ISD::CTLZ_ZERO_POISON, MVT::i64, Expand);
  }
  setOperationAction(ISD::BSWAP    , MVT::i64, Expand);
  setOperationAction(ISD::ROTL     , MVT::i64, Expand);
  setOperationAction(ISD::ROTR     , MVT::i64, Expand);

  setOperationAction(ISD::SREM     , MVT::i64, Custom);
  setOperationAction(ISD::UREM     , MVT::i64, Custom);
  setOperationAction(ISD::SDIV     , MVT::i64, Custom);
  setOperationAction(ISD::UDIV     , MVT::i64, Custom);
  setOperationAction(ISD::TRAPPING_SREM, MVT::i64, Custom);
  setOperationAction(ISD::TRAPPING_UREM, MVT::i64, Custom);
  setOperationAction(ISD::TRAPPING_SDIV, MVT::i64, Custom);
  setOperationAction(ISD::TRAPPING_UDIV, MVT::i64, Custom);
  setOperationAction(ISD::SDIVREM  , MVT::i64, Expand);
  setOperationAction(ISD::UDIVREM  , MVT::i64, Expand);

  setOperationAction(ISD::ADDC     , MVT::i64, Expand);
  setOperationAction(ISD::ADDE     , MVT::i64, Expand);
  setOperationAction(ISD::SUBC     , MVT::i64, Expand);
  setOperationAction(ISD::SUBE     , MVT::i64, Expand);

  setOperationAction(ISD::UMUL_LOHI, MVT::i64, Expand);
  setOperationAction(ISD::SMUL_LOHI, MVT::i64, Expand);
  setOperationAction(ISD::MULHS    , MVT::i64, Custom);

  setOperationAction(ISD::SRL_PARTS, MVT::i64, Expand);
  setOperationAction(ISD::SRA_PARTS, MVT::i64, Expand);
  setOperationAction(ISD::SHL_PARTS, MVT::i64, Expand);

  // Base Alpha ISA has rpcc for cycle counter reads.
  setOperationAction(ISD::READCYCLECOUNTER, MVT::i64, Legal);

  // We don't support sin/cos/pow; hardware sqrt requires FIX (EV6+).
  setOperationAction(ISD::FSIN , MVT::f64, Expand);
  setOperationAction(ISD::FCOS , MVT::f64, Expand);
  setOperationAction(ISD::FSIN , MVT::f32, Expand);
  setOperationAction(ISD::FCOS , MVT::f32, Expand);

  setOperationAction(ISD::FSQRT, MVT::f64, STI.hasFIX() ? Legal : Expand);
  setOperationAction(ISD::FSQRT, MVT::f32, STI.hasFIX() ? Legal : Expand);

  for (MVT VT : {MVT::f32, MVT::f64}) {
    setOperationAction({ISD::STRICT_FADD, ISD::STRICT_FSUB, ISD::STRICT_FMUL,
                        ISD::STRICT_FDIV, ISD::STRICT_FSETCC,
                        ISD::STRICT_FSETCCS},
                       VT, Legal);
    if (STI.hasFIX())
      setOperationAction(ISD::STRICT_FSQRT, VT, Legal);
  }
  setOperationAction(ISD::STRICT_FP_ROUND, MVT::f32, Legal);
  setOperationAction(ISD::STRICT_FP_EXTEND, MVT::f64, Legal);

  setOperationAction(ISD::FPOW , MVT::f32, Expand);
  setOperationAction(ISD::FPOW , MVT::f64, Expand);

  setOperationAction(ISD::FMA, MVT::f64, Expand);
  setOperationAction(ISD::FMA, MVT::f32, Expand);

  // f32 registers hold canonical T_floating values, so SETCC on f32 is legal
  // directly via cmpt*/su without cvtst/s promotion.
  setOperationAction(ISD::SETCC, MVT::f32, Legal);

  // Base Alpha ISA has fcmov* for FP selects on all CPUs (EV4+); keep
  // ISD::SELECT Legal for f32/f64 to avoid SELECT <-> SELECT_CC ping-pong
  // when !hasFIX() (integer-conditioned FP selects use SELECT_I_F4/F8).
  if (STI.hasFIX()) {
    setOperationAction(ISD::BITCAST, MVT::f32, Custom);
    setOperationAction(ISD::BITCAST, MVT::i32, Custom);
    setTargetDAGCombine(ISD::BITCAST);
  } else {
    setOperationAction(ISD::BITCAST, MVT::f32, Expand);
    setOperationAction(ISD::BITCAST, MVT::f64, Expand);
    setOperationAction(ISD::BITCAST, MVT::i64, Expand);
  }

  setOperationAction(ISD::ADDRSPACECAST, MVT::i64, Custom);
  setOperationAction(ISD::ADDRSPACECAST, MVT::i32, Custom);
  setTargetDAGCombine(ISD::LOAD);
  setTargetDAGCombine(ISD::STORE);
  setTargetDAGCombine(ISD::ADDRSPACECAST);
  setTargetDAGCombine(ISD::ATOMIC_LOAD);
  setTargetDAGCombine(ISD::ATOMIC_STORE);

  setOperationAction(ISD::PREFETCH, MVT::Other, Legal);
  setOperationAction(ISD::EH_LABEL, MVT::Other, Expand);

  // Not implemented yet.
  setOperationAction(ISD::STACKSAVE, MVT::Other, Expand);
  setOperationAction(ISD::STACKRESTORE, MVT::Other,
                     STI.isAlpha32() ? Custom : Expand);
  // Windows probes alloca'd stack when the function asks for inline probes;
  // lowerDYNAMIC_STACKALLOC otherwise defers to the expansion.
  setOperationAction(ISD::DYNAMIC_STACKALLOC, MVT::i64,
                     STI.getTargetTriple().isOSWindows() ? Custom : Expand);
  if (STI.isAlpha32())
    setOperationAction(ISD::DYNAMIC_STACKALLOC, MVT::i32, Custom);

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
  setOperationAction(ISD::BlockAddress, MVT::i64, Custom);
  if (STI.getTargetTriple().isOSWindows())
    setOperationAction(ISD::SPONENTRY, MVT::i64, Custom);

  setMaxAtomicSizeInBitsSupported(64);
  setMinCmpXchgSizeInBits(32);
  setOperationAction(ISD::ATOMIC_LOAD,  MVT::i64, Custom);
  setOperationAction(ISD::ATOMIC_STORE, MVT::i64, Custom);
  for (unsigned ExtType : {ISD::EXTLOAD, ISD::ZEXTLOAD, ISD::SEXTLOAD})
    setAtomicLoadExtAction(ExtType, MVT::i64, {MVT::i8, MVT::i16, MVT::i32},
                           Custom);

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
  if (!VT.isVector())
    return MVT::i64;
  return VT.changeVectorElementTypeToInteger();
}

bool AlphaTargetLowering::isCheapToSpeculateCttz(Type *Ty) const {
  return Subtarget.hasCT();
}

bool AlphaTargetLowering::isCheapToSpeculateCtlz(Type *Ty) const {
  return Subtarget.hasCT();
}

bool AlphaTargetLowering::isLegalAddressingMode(const DataLayout &DL,
                                                const AddrMode &AM, Type *Ty,
                                                unsigned AddrSpace,
                                                Instruction *I) const {
  // Alpha memory instructions support BaseReg + signed 16-bit displacement only.
  if (AM.BaseGV || AM.Scale != 0)
    return false;
  return isInt<16>(AM.BaseOffs);
}

bool AlphaTargetLowering::isLegalICmpImmediate(int64_t Imm) const {
  return Imm >= 0 && Imm <= 255;
}

bool AlphaTargetLowering::isLegalAddImmediate(int64_t Imm) const {
  if (isInt<16>(Imm))
    return true;
  return (Imm & 0xFFFF) == 0 && isInt<16>(Imm >> 16);
}

bool AlphaTargetLowering::isTruncateFree(Type *FromTy, Type *ToTy) const {
  if (!FromTy->isIntegerTy() || !ToTy->isIntegerTy())
    return false;
  return FromTy->getPrimitiveSizeInBits() > ToTy->getPrimitiveSizeInBits();
}

bool AlphaTargetLowering::isTruncateFree(EVT FromVT, EVT ToVT) const {
  if (FromVT.isVector() || ToVT.isVector() || !FromVT.isInteger() ||
      !ToVT.isInteger())
    return false;
  return FromVT.getSizeInBits() > ToVT.getSizeInBits();
}

bool AlphaTargetLowering::isZExtFree(SDValue Val, EVT VT2) const {
  if (auto *LD = dyn_cast<LoadSDNode>(Val)) {
    EVT MemVT = LD->getMemoryVT();
    if (Subtarget.hasBWX() && (MemVT == MVT::i8 || MemVT == MVT::i16))
      return true;
  }
  switch (Val.getOpcode()) {
  case ISD::SETCC:
  case ISD::CTLZ:
  case ISD::CTLZ_ZERO_POISON:
  case ISD::CTTZ:
  case ISD::CTTZ_ZERO_POISON:
  case ISD::CTPOP:
    return !Val.getValueType().isVector();
  default:
    return false;
  }
}

bool AlphaTargetLowering::shouldConvertConstantLoadToIntImm(
    const APInt &Imm, Type *Ty) const {
  if (!Ty->isIntegerTy() || Imm.getBitWidth() > 64)
    return false;
  int64_t Val = Imm.getSExtValue();
  if (isInt<32>(Val))
    return true;
  uint64_t UVal = static_cast<uint64_t>(Val);
  if ((UVal >> 32) == 0 || isMask_64(UVal))
    return true;
  // Byte-masks synthesize as `lda -1` + `zapnot` (2 instructions).
  bool IsByteMask = true;
  for (unsigned I = 0; I < 8; ++I) {
    unsigned Byte = (UVal >> (8 * I)) & 0xFF;
    if (Byte != 0 && Byte != 0xFF) {
      IsByteMask = false;
      break;
    }
  }
  if (IsByteMask)
    return true;
  // Shifted signed/unsigned 16-bit immediate synthesizes as `lda` + `sll`.
  unsigned TZ = llvm::countr_zero(UVal);
  if (TZ > 0 && TZ < 64 && (isInt<16>(Val >> TZ) || (UVal >> TZ) <= 32767))
    return true;
  return false;
}

bool AlphaTargetLowering::hasAndNot(SDValue X) const {
  return !X.getValueType().isVector();
}

bool AlphaTargetLowering::shouldReduceLoadWidth(
    SDNode *Load, ISD::LoadExtType ExtTy, EVT NewVT,
    std::optional<unsigned> ByteOffset) const {
  return Subtarget.hasBWX() || NewVT.getSizeInBits() >= 32;
}

const char *AlphaTargetLowering::getTargetNodeName(unsigned Opcode) const {
  switch (Opcode) {
  default: return 0;
  case AlphaISD::CVTQT_: return "Alpha::CVTQT_";
  case AlphaISD::CVTQS_: return "Alpha::CVTQS_";
  case AlphaISD::CVTTQ_: return "Alpha::CVTTQ_";
  case AlphaISD::FTOIS: return "Alpha::FTOIS";
  case AlphaISD::ITOFS: return "Alpha::ITOFS";
  case AlphaISD::GPRelHi: return "Alpha::GPRelHi";
  case AlphaISD::GPRelLo: return "Alpha::GPRelLo";
  case AlphaISD::RefQ3: return "Alpha::RefQ3";
  case AlphaISD::RefQ2: return "Alpha::RefQ2";
  case AlphaISD::RefQ1: return "Alpha::RefQ1";
  case AlphaISD::SecRelHi: return "Alpha::SecRelHi";
  case AlphaISD::SecRelLo: return "Alpha::SecRelLo";
  case AlphaISD::RelLit: return "Alpha::RelLit";
  case AlphaISD::TPRelHi:
    return "Alpha::TPRelHi";
  case AlphaISD::TPRelLo:
    return "Alpha::TPRelLo";
  case AlphaISD::GOTTPRel:
    return "Alpha::GOTTPRel";
  case AlphaISD::RDUNIQUE:
    return "Alpha::RDUNIQUE";
  case AlphaISD::RDTEB:
    return "Alpha::RDTEB";
  case AlphaISD::LDQ_U: return "Alpha::LDQ_U";
  case AlphaISD::STQ_U: return "Alpha::STQ_U";
  case AlphaISD::EXTBL: return "Alpha::EXTBL";
  case AlphaISD::EXTWL: return "Alpha::EXTWL";
  case AlphaISD::EXTWH: return "Alpha::EXTWH";
  case AlphaISD::INSBL: return "Alpha::INSBL";
  case AlphaISD::INSWL: return "Alpha::INSWL";
  case AlphaISD::INSWH: return "Alpha::INSWH";
  case AlphaISD::MSKBL: return "Alpha::MSKBL";
  case AlphaISD::MSKWL: return "Alpha::MSKWL";
  case AlphaISD::MSKWH: return "Alpha::MSKWH";
  case AlphaISD::STB_RMW: return "Alpha::STB_RMW";
  case AlphaISD::STW_RMW: return "Alpha::STW_RMW";
  case AlphaISD::STW_U_RMW: return "Alpha::STW_U_RMW";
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

static SDValue LowerJumpTable(SDValue Op, SelectionDAG &DAG,
                              const AlphaSubtarget &STI) {
  EVT PtrVT = Op.getValueType();
  JumpTableSDNode *JT = cast<JumpTableSDNode>(Op);
  SDValue JTI = DAG.getTargetJumpTable(JT->getIndex(), PtrVT);
  SDLoc dl(Op);

  if (DAG.getMachineFunction().getTarget().getTargetTriple().isOSBinFormatCOFF())
    return lowerCOFFAddress(JTI, dl, DAG, STI);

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

bool AlphaTargetLowering::isEligibleForTailCall(
    const TargetLowering::CallLoweringInfo &CLI, unsigned NumBytes) const {
  return CLI.CB && CLI.CB->isMustTailCall();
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

  // Forward unallocated incoming parameter registers across variadic musttail
  // thunks (e.g. Microsoft C++ vcall thunks).
  if (IsTailCall && isVarArg && CLI.CB && CLI.CB->isMustTailCall()) {
    const auto *FuncInfo =
        DAG.getMachineFunction().getInfo<AlphaMachineFunctionInfo>();
    for (const auto &F : FuncInfo->getForwardedMustTailRegParms()) {
      SDValue Val = DAG.getCopyFromReg(Chain, dl, F.VReg, F.VT);
      RegsToPass.emplace_back(F.PReg, Val);
    }
  }

  // Walk the register/memloc assignments, inserting copies/loads.
  for (unsigned i = 0, e = ArgLocs.size(); i != e; ++i) {
    CCValAssign &VA = ArgLocs[i];
    ISD::ArgFlagsTy Flags = Outs[i].Flags;
    SDValue Arg = OutVals[i];

    // Both Alpha OSF/ELF and Windows NT ABIs require 32-bit integer arguments
    // to be canonically sign-extended to 64 bits.
    if (Flags.isByVal()) {
      assert(VA.isMemLoc() && "ByVal arguments are passed on the stack");
      SDValue PtrOff;
      MachinePointerInfo DstMPI;
      if (IsTailCall) {
        int FI = DAG.getMachineFunction().getFrameInfo().CreateFixedObject(
            std::max(1u, Flags.getByValSize()), VA.getLocMemOffset(),
            /*IsImmutable=*/false, /*isAliased=*/true);
        PtrOff = DAG.getFrameIndex(FI, MVT::i64);
        DstMPI = MachinePointerInfo::getFixedStack(DAG.getMachineFunction(), FI);
      } else {
        EVT PtrVT = getPointerTy(DAG.getDataLayout());
        if (StackPtr.getNode() == 0)
          StackPtr = DAG.getCopyFromReg(Chain, dl, Alpha::R30, MVT::i64);
        SDValue SP = PtrVT == MVT::i64
                         ? StackPtr
                         : DAG.getNode(ISD::TRUNCATE, dl, PtrVT, StackPtr);
        PtrOff = DAG.getNode(
            ISD::ADD, dl, PtrVT, SP,
            DAG.getIntPtrConstant(VA.getLocMemOffset(), dl));
      }
      SDValue SizeNode = DAG.getConstant(Flags.getByValSize(), dl, MVT::i64);
      MemOpChains.push_back(DAG.getMemcpy(
          Chain, dl, PtrOff, Arg, SizeNode, Flags.getNonZeroByValAlign(),
          Flags.getNonZeroByValAlign(), /*isVolatile=*/false,
          /*AlwaysInline=*/false, /*CI=*/nullptr, std::nullopt,
          DstMPI, MachinePointerInfo()));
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
      case CCValAssign::BCvt:
        Arg = DAG.getNode(ISD::BITCAST, dl, VA.getLocVT(), Arg);
        break;
      }
    }

    // Arguments that can be passed on register must be kept at RegsToPass
    // vector
    if (VA.isRegLoc()) {
      RegsToPass.push_back(std::make_pair(VA.getLocReg(), Arg));

    } else {
      assert(VA.isMemLoc());

      SDValue PtrOff;
      MachinePointerInfo DstMPI;
      if (IsTailCall) {
        int FI = DAG.getMachineFunction().getFrameInfo().CreateFixedObject(
            8, VA.getLocMemOffset(), /*IsImmutable=*/false,
            /*isAliased=*/true);
        PtrOff = DAG.getFrameIndex(FI, MVT::i64);
        DstMPI = MachinePointerInfo::getFixedStack(DAG.getMachineFunction(), FI);
      } else {
        if (StackPtr.getNode() == 0)
          StackPtr = DAG.getCopyFromReg(Chain, dl, Alpha::R30, MVT::i64);

        PtrOff = DAG.getNode(
            ISD::ADD, dl, MVT::i64, StackPtr,
            DAG.getConstant(VA.getLocMemOffset(), dl, MVT::i64));
      }

      MemOpChains.push_back(DAG.getStore(Chain, dl, Arg, PtrOff, DstMPI));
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
  if (Callee.getValueType() == MVT::i32)
    Callee = signExtendI32(DAG, dl, Callee);
  // On ELF, tail calls must pass the target entry address in $27 so the callee
  // can compute its $gp, so only convert to TargetGlobalAddress/ExternalSymbol
  // for non-tail calls or COFF direct tail calls.
  if (GlobalAddressSDNode *G = dyn_cast<GlobalAddressSDNode>(Callee)) {
    // On COFF, dllimport callees must be loaded from __imp_<sym> and called
    // indirectly via JSR/JMP rather than direct BSR/BR.
    if ((!IsCOFF || !G->getGlobal()->hasDLLImportStorageClass()) &&
        (IsCOFF || !IsTailCall))
      Callee = DAG.getTargetGlobalAddress(G->getGlobal(), dl, MVT::i64,
                                          G->getOffset());
  } else if (ExternalSymbolSDNode *E = dyn_cast<ExternalSymbolSDNode>(Callee)) {
    if (IsCOFF || !IsTailCall)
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
    if (shouldSignExtendI32(Ins[i].ArgVT, VA.getLocVT()))
      RetValue = DAG.getNode(ISD::AssertSext, dl, VA.getLocVT(), RetValue,
                             DAG.getValueType(MVT::i32));
    else if (VA.getLocInfo() == CCValAssign::SExt)
      RetValue = DAG.getNode(ISD::AssertSext, dl, VA.getLocVT(), RetValue,
                             DAG.getValueType(VA.getValVT()));
    else if (VA.getLocInfo() == CCValAssign::ZExt)
      RetValue = DAG.getNode(ISD::AssertZext, dl, VA.getLocVT(), RetValue,
                             DAG.getValueType(VA.getValVT()));

    if (VA.getLocInfo() == CCValAssign::BCvt)
      RetValue = DAG.getNode(ISD::BITCAST, dl, VA.getValVT(), RetValue);
    else if (VA.getLocInfo() != CCValAssign::Full)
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

  bool HasMustTail = false;
  for (const BasicBlock &BB : MF.getFunction()) {
    for (const Instruction &I : BB) {
      if (const auto *CB = dyn_cast<CallBase>(&I); CB && CB->isMustTailCall()) {
        HasMustTail = true;
        break;
      }
    }
    if (HasMustTail)
      break;
  }

  SmallVector<CCValAssign, 16> ArgLocs;
  CCState CCInfo(CallConv, isVarArg, MF, ArgLocs, *DAG.getContext());
  CCInfo.AnalyzeFormalArguments(Ins, CC_Alpha);

  SmallVector<SDValue, 8> MemArgChains;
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
      if (Flags.isSRet() && !FuncInfo->getSRetReturnReg())
        FuncInfo->setSRetReturnReg(VReg);
      if (VA.getLocInfo() == CCValAssign::BCvt) {
        ArgVal = DAG.getNode(ISD::BITCAST, dl, VA.getValVT(), ArgVal);
      } else if (shouldSignExtendI32(Ins[i].ArgVT, RegVT)) {
        const Type *OrigTy =
            Ins[i].getOrigArgIndex() < MF.getFunction().arg_size()
                ? MF.getFunction().getArg(Ins[i].getOrigArgIndex())->getType()
                : nullptr;
        const auto *PT = dyn_cast_or_null<PointerType>(OrigTy);
        // Do not assume canonical sign-extension for __ptr32 __uptr (AS 271).
        if (!PT || PT->getAddressSpace() != 271)
          ArgVal = DAG.getNode(ISD::AssertSext, dl, MVT::i64, ArgVal,
                               DAG.getValueType(MVT::i32));
      } else if (has32BitPointers(DAG) && RegVT == MVT::i64 &&
                 Ins[i].getOrigArgIndex() < MF.getFunction().arg_size()) {
        const Type *OrigTy =
            MF.getFunction().getArg(Ins[i].getOrigArgIndex())->getType();
        if (const auto *PT = dyn_cast<PointerType>(OrigTy);
            PT && PT->getAddressSpace() != 271 &&
            PT->getAddressSpace() != 272) {
          ArgVal = DAG.getNode(ISD::AssertSext, dl, MVT::i64, ArgVal,
                               DAG.getValueType(MVT::i32));
        } else if (Flags.isSExt() && Ins[i].ArgVT.isInteger() &&
                   Ins[i].ArgVT.getSizeInBits() < 64) {
          ArgVal = DAG.getNode(ISD::AssertSext, dl, MVT::i64, ArgVal,
                               DAG.getValueType(Ins[i].ArgVT));
        } else if (Flags.isZExt() && Ins[i].ArgVT.isInteger() &&
                   Ins[i].ArgVT.getSizeInBits() < 64) {
          ArgVal = DAG.getNode(ISD::AssertZext, dl, MVT::i64, ArgVal,
                               DAG.getValueType(Ins[i].ArgVT));
        }
      } else if (Flags.isSExt() && RegVT == MVT::i64 &&
                 Ins[i].ArgVT.isInteger() && Ins[i].ArgVT.getSizeInBits() < 64) {
        ArgVal = DAG.getNode(ISD::AssertSext, dl, MVT::i64, ArgVal,
                             DAG.getValueType(Ins[i].ArgVT));
      } else if (Flags.isZExt() && RegVT == MVT::i64 &&
                 Ins[i].ArgVT.isInteger() && Ins[i].ArgVT.getSizeInBits() < 64) {
        ArgVal = DAG.getNode(ISD::AssertZext, dl, MVT::i64, ArgVal,
                             DAG.getValueType(Ins[i].ArgVT));
      }
    } else {
      assert(VA.isMemLoc());
      if (Flags.isByVal()) {
        unsigned Size = std::max(1u, Flags.getByValSize());
        int FI = MFI.CreateFixedObject(Size, VA.getLocMemOffset(),
                                       /*IsImmutable=*/false);
        ArgVal = DAG.getFrameIndex(FI, MVT::i64);
      } else {
        int FI = MFI.CreateFixedObject(8, VA.getLocMemOffset(),
                                       /*IsImmutable=*/!HasMustTail);
        SDValue FIN = DAG.getFrameIndex(FI, MVT::i64);
        ArgVal = DAG.getLoad(VA.getValVT(), dl, Chain, FIN,
                             MachinePointerInfo::getFixedStack(MF, FI));
        if (HasMustTail)
          MemArgChains.push_back(ArgVal.getValue(1));
      }
    }
    InVals.push_back(ArgVal);
  }
  if (!MemArgChains.empty()) {
    MemArgChains.push_back(Chain);
    Chain = DAG.getNode(ISD::TokenFactor, dl, MVT::Other, MemArgChains);
  }

  // If the function takes variable arguments, either forward unallocated
  // parameter registers for variadic musttail thunks (e.g. MSVC vcall thunks)
  // or spill them into the register save area below incoming $30:
  //   [CFA - 96 .. CFA - 49]: $f16..$f21
  //   [CFA - 48 .. CFA -  1]: $16..$21  (VarArgsBase)
  //   [CFA +  0 ..         ]: stack overflow arguments
  if (isVarArg) {
    static const MCPhysReg IntArgRegs[] = {
        Alpha::R16, Alpha::R17, Alpha::R18, Alpha::R19, Alpha::R20, Alpha::R21};
    static const MCPhysReg FPArgRegs[] = {
        Alpha::F16, Alpha::F17, Alpha::F18, Alpha::F19, Alpha::F20, Alpha::F21};

    unsigned FirstUnalloc = CCInfo.getFirstUnallocated(IntArgRegs);
    if (MFI.hasMustTailInVarArgFunc()) {
      auto &Forwards = FuncInfo->getForwardedMustTailRegParms();
      for (unsigned i = FirstUnalloc; i < 6; ++i) {
        unsigned IntVReg = AddLiveIn(MF, IntArgRegs[i], &Alpha::GPRCRegClass);
        Forwards.emplace_back(IntVReg, IntArgRegs[i], MVT::i64);
        unsigned FPVReg = AddLiveIn(MF, FPArgRegs[i], &Alpha::F8RCRegClass);
        Forwards.emplace_back(FPVReg, FPArgRegs[i], MVT::f64);
      }
    }

    if (!MFI.hasMustTailInVarArgFunc() || MFI.hasVAStart()) {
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
        MemOps.push_back(DAG.getStore(
            Chain, dl, IntVal, DAG.getFrameIndex(IntFI, MVT::i64),
            MachinePointerInfo::getFixedStack(MF, IntFI)));

        int FPFI = MFI.CreateFixedObject(8, -8 * static_cast<int>(12 - i),
                                         /*IsImmutable=*/false);
        unsigned FPVReg = AddLiveIn(MF, FPArgRegs[i], &Alpha::F8RCRegClass);
        SDValue FPVal = DAG.getCopyFromReg(Chain, dl, FPVReg, MVT::f64);
        MemOps.push_back(DAG.getStore(
            Chain, dl, FPVal, DAG.getFrameIndex(FPFI, MVT::i64),
            MachinePointerInfo::getFixedStack(MF, FPFI)));
      }
      if (!MemOps.empty())
        Chain = DAG.getNode(ISD::TokenFactor, dl, MVT::Other, MemOps);
    }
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
  MachineFunction &MF = DAG.getMachineFunction();
  AlphaMachineFunctionInfo *FuncInfo = MF.getInfo<AlphaMachineFunctionInfo>();
  SmallVector<CCValAssign, 16> RVLocs;
  CCState CCInfo(CallConv, isVarArg, MF, RVLocs, *DAG.getContext());
  CCInfo.AnalyzeReturn(Outs, RetCC_Alpha);

  SDValue Glue;
  SmallVector<SDValue, 4> RetOps(1, Chain);

  for (unsigned i = 0, e = RVLocs.size(); i != e; ++i) {
    CCValAssign &VA = RVLocs[i];
    assert(VA.isRegLoc() && "Can only return in registers!");
    SDValue Val = OutVals[i];

    // Both Alpha OSF/ELF and Windows AXP64 ABIs require 32-bit integer return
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
      case CCValAssign::BCvt:
        Val = DAG.getNode(ISD::BITCAST, dl, VA.getLocVT(), Val);
        break;
      }
    }

    Chain = DAG.getCopyToReg(Chain, dl, VA.getLocReg(), Val, Glue);
    Glue = Chain.getValue(1);
    RetOps.push_back(DAG.getRegister(VA.getLocReg(), VA.getLocVT()));
  }

  // Alpha C ABI (Tru64/OSF & Windows NT): functions with hidden sret return
  // the sret pointer in $0.
  if (Register SRetReg = FuncInfo->getSRetReturnReg();
      SRetReg && Outs.empty()) {
    SDValue Val = DAG.getCopyFromReg(Chain, dl, SRetReg, MVT::i64);
    if (has32BitPointers(DAG))
      Val = signExtendI32(DAG, dl, Val);
    Chain = DAG.getCopyToReg(Chain, dl, Alpha::R0, Val, Glue);
    Glue = Chain.getValue(1);
    RetOps.push_back(DAG.getRegister(Alpha::R0, MVT::i64));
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

bool AlphaTargetLowering::shouldSignExtendPointers() const {
  return Subtarget.isAlpha32();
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
  // Alpha Windows uses an 8 KB (8192-byte) virtual memory page size.
  unsigned Size =
      MF.getFunction().getFnAttributeAsParsedInteger("stack-probe-size", 8192);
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
  case ISD::JumpTable: return LowerJumpTable(Op, DAG, Subtarget);
  case ISD::DYNAMIC_STACKALLOC:
    return lowerDYNAMIC_STACKALLOC(Op, DAG);

  case ISD::ATOMIC_LOAD: {
    auto *AN = cast<AtomicSDNode>(Op);
    EVT MemVT = AN->getMemoryVT();
    SDValue Chain = AN->getChain();
    SDValue Ptr = AN->getBasePtr();
    AtomicOrdering Ord = AN->getSuccessOrdering();
    // AtomicExpandPass inserts IR fences when shouldInsertFencesForAtomic() is
    // true; emit fences defensively if any stronger ordering reaches here.
    if (Ord == AtomicOrdering::SequentiallyConsistent)
      Chain = DAG.getNode(
          ISD::ATOMIC_FENCE, dl, MVT::Other, Chain,
          DAG.getTargetConstant(static_cast<uint64_t>(Ord), dl, MVT::i64),
          DAG.getTargetConstant(static_cast<uint64_t>(AN->getSyncScopeID()), dl,
                                MVT::i64));
    SDValue LD;
    if (MemVT == MVT::i64) {
      LD = DAG.getLoad(MVT::i64, dl, Chain, Ptr, AN->getMemOperand());
    } else {
      ISD::LoadExtType ExtType = AN->getExtensionType();
      if (ExtType == ISD::NON_EXTLOAD)
        ExtType = (MemVT == MVT::i32) ? ISD::SEXTLOAD : ISD::ZEXTLOAD;
      LD = DAG.getExtLoad(ExtType, dl, MVT::i64, Chain, Ptr, MemVT,
                          AN->getMemOperand());
    }
    SDValue ResChain = LD.getValue(1);
    if (isAcquireOrStronger(Ord))
      ResChain = DAG.getNode(
          ISD::ATOMIC_FENCE, dl, MVT::Other, ResChain,
          DAG.getTargetConstant(static_cast<uint64_t>(Ord), dl, MVT::i64),
          DAG.getTargetConstant(static_cast<uint64_t>(AN->getSyncScopeID()), dl,
                                MVT::i64));
    return DAG.getMergeValues({LD.getValue(0), ResChain}, dl);
  }
  case ISD::ATOMIC_STORE: {
    auto *AN = cast<AtomicSDNode>(Op);
    EVT MemVT = AN->getMemoryVT();
    SDValue Chain = AN->getChain();
    SDValue Ptr = AN->getBasePtr();
    SDValue Val = AN->getVal();
    AtomicOrdering Ord = AN->getSuccessOrdering();
    if (isReleaseOrStronger(Ord))
      Chain = DAG.getNode(
          ISD::ATOMIC_FENCE, dl, MVT::Other, Chain,
          DAG.getTargetConstant(static_cast<uint64_t>(Ord), dl, MVT::i64),
          DAG.getTargetConstant(static_cast<uint64_t>(AN->getSyncScopeID()), dl,
                                MVT::i64));
    SDValue ST = (MemVT == MVT::i64)
                     ? DAG.getStore(Chain, dl, Val, Ptr, AN->getMemOperand())
                     : DAG.getTruncStore(Chain, dl, Val, Ptr, MemVT,
                                         AN->getMemOperand());
    if (Ord == AtomicOrdering::SequentiallyConsistent)
      ST = DAG.getNode(
          ISD::ATOMIC_FENCE, dl, MVT::Other, ST,
          DAG.getTargetConstant(static_cast<uint64_t>(Ord), dl, MVT::i64),
          DAG.getTargetConstant(static_cast<uint64_t>(AN->getSyncScopeID()), dl,
                                MVT::i64));
    return ST;
  }
  case ISD::LOAD: {
    LoadSDNode *LD = cast<LoadSDNode>(Op);
    if (Subtarget.hasBWX())
      return SDValue();
    EVT MemVT = LD->getMemoryVT();
    if (MemVT != MVT::i8 && MemVT != MVT::i16)
      return SDValue();
    SDValue Chain = LD->getChain();
    SDValue Ptr = LD->getBasePtr();
    ISD::LoadExtType ExtType = LD->getExtensionType();
    SDValue Val, NewChain;
    if (MemVT == MVT::i8) {
      SDValue Q = DAG.getNode(AlphaISD::LDQ_U, dl,
                              DAG.getVTList(MVT::i64, MVT::Other), Chain, Ptr);
      NewChain = Q.getValue(1);
      Val = DAG.getNode(AlphaISD::EXTBL, dl, MVT::i64, Q, Ptr);
      if (ExtType == ISD::SEXTLOAD) {
        Val = DAG.getNode(ISD::SHL, dl, MVT::i64, Val,
                          DAG.getConstant(56, dl, MVT::i64));
        Val = DAG.getNode(ISD::SRA, dl, MVT::i64, Val,
                          DAG.getConstant(56, dl, MVT::i64));
      }
    } else {
      if (LD->getAlign() >= Align(2)) {
        SDValue Q = DAG.getNode(AlphaISD::LDQ_U, dl,
                                DAG.getVTList(MVT::i64, MVT::Other), Chain,
                                Ptr);
        NewChain = Q.getValue(1);
        Val = DAG.getNode(AlphaISD::EXTWL, dl, MVT::i64, Q, Ptr);
      } else {
        SDValue Ptr1 = DAG.getNode(ISD::ADD, dl, MVT::i64, Ptr,
                                   DAG.getConstant(1, dl, MVT::i64));
        SDValue QLo = DAG.getNode(AlphaISD::LDQ_U, dl,
                                  DAG.getVTList(MVT::i64, MVT::Other), Chain,
                                  Ptr);
        SDValue QHi = DAG.getNode(AlphaISD::LDQ_U, dl,
                                  DAG.getVTList(MVT::i64, MVT::Other), Chain,
                                  Ptr1);
        NewChain = DAG.getNode(ISD::TokenFactor, dl, MVT::Other,
                               QLo.getValue(1), QHi.getValue(1));
        SDValue Lo = DAG.getNode(AlphaISD::EXTWL, dl, MVT::i64, QLo, Ptr);
        SDValue Hi = DAG.getNode(AlphaISD::EXTWH, dl, MVT::i64, QHi, Ptr);
        Val = DAG.getNode(ISD::OR, dl, MVT::i64, Lo, Hi);
      }
      if (ExtType == ISD::SEXTLOAD) {
        Val = DAG.getNode(ISD::SHL, dl, MVT::i64, Val,
                          DAG.getConstant(48, dl, MVT::i64));
        Val = DAG.getNode(ISD::SRA, dl, MVT::i64, Val,
                          DAG.getConstant(48, dl, MVT::i64));
      }
    }
    return DAG.getMergeValues({Val, NewChain}, dl);
  }
  case ISD::STORE: {
    StoreSDNode *ST = cast<StoreSDNode>(Op);
    if (Subtarget.hasBWX() || !ST->isTruncatingStore())
      return SDValue();
    EVT MemVT = ST->getMemoryVT();
    if (MemVT != MVT::i8 && MemVT != MVT::i16)
      return SDValue();
    SDValue Chain = ST->getChain();
    SDValue Val = ST->getValue();
    SDValue Ptr = ST->getBasePtr();
    // Emit indivisible non-BWX RMW store nodes that select to post-RA pseudos
    // (expanded in AlphaExpandPseudoPass after scheduling and RA). Keeping
    // ldq_u .. stq_u indivisible prevents pre-RA/post-RA schedulers from
    // interleaving another store to the same 8-byte quadword between the load
    // and store when SelectionDAG parallelizes sub-quadword TokenFactor chains.
    if (MemVT == MVT::i8)
      return DAG.getNode(AlphaISD::STB_RMW, dl, MVT::Other, Chain, Val, Ptr);
    if (ST->getAlign() >= Align(2))
      return DAG.getNode(AlphaISD::STW_RMW, dl, MVT::Other, Chain, Val, Ptr);
    return DAG.getNode(AlphaISD::STW_U_RMW, dl, MVT::Other, Chain, Val, Ptr);
  }
  case ISD::MULHS: {
    // Lower mulhs explicitly using umulh + conditional adjustments so DAGCombine
    // folds away the adjustment whenever either operand has a known sign bit.
    SDValue A = Op.getOperand(0);
    SDValue B = Op.getOperand(1);
    SDValue Hi = DAG.getNode(ISD::MULHU, dl, MVT::i64, A, B);
    SDValue Zero = DAG.getConstant(0, dl, MVT::i64);
    SDValue NegA = DAG.getSetCC(dl, MVT::i64, A, Zero, ISD::SETLT);
    SDValue NegB = DAG.getSetCC(dl, MVT::i64, B, Zero, ISD::SETLT);
    SDValue CorrA = DAG.getNode(ISD::SELECT, dl, MVT::i64, NegA, B, Zero);
    SDValue CorrB = DAG.getNode(ISD::SELECT, dl, MVT::i64, NegB, A, Zero);
    SDValue Corr = DAG.getNode(ISD::ADD, dl, MVT::i64, CorrA, CorrB);
    return DAG.getNode(ISD::SUB, dl, MVT::i64, Hi, Corr);
  }
  case ISD::BITCAST: {
    EVT DstVT = Op.getValueType();
    SDValue Src = Op.getOperand(0);
    EVT SrcVT = Src.getValueType();
    if (Subtarget.hasFIX() && DstVT == MVT::f32 && SrcVT == MVT::i32) {
      SDValue Ext = DAG.getNode(ISD::ANY_EXTEND, dl, MVT::i64, Src);
      return DAG.getNode(AlphaISD::ITOFS, dl, MVT::f32, Ext);
    }
    if (!Subtarget.hasFIX() &&
        (DstVT == MVT::v8i8 || DstVT == MVT::v4i16)) {
      // GPR-to-GPR bitcasts are zero-cost register-class copies; f64 -> V64RC
      // must expand through memory when FIX (ftoit) is unavailable.
      if (SrcVT == MVT::i64 || SrcVT == MVT::v8i8 || SrcVT == MVT::v4i16)
        return Op;
      return SDValue();
    }
    return SDValue();
  }
  case ISD::IS_FPCLASS: {
    SDValue Src = Op.getOperand(0);
    if (Src.getValueType() != MVT::f32)
      return SDValue();
    EVT ResVT = Op.getValueType();
    unsigned Test =
        static_cast<unsigned>(Op.getConstantOperandVal(1)) & fcAllFlags;
    if (Test == fcNone)
      return DAG.getConstant(0, dl, ResVT);
    if (Test == fcAllFlags)
      return DAG.getConstant(1, dl, ResVT);

    // Extract the IEEE-754 binary32 bit pattern zero-extended in i64.
    SDValue Bits;
    if (Subtarget.hasFIX()) {
      Bits = DAG.getNode(AlphaISD::FTOIS, dl, MVT::i64, Src);
    } else {
      SDValue StackPtr = DAG.CreateStackTemporary(MVT::f32, 4);
      auto *FI = cast<FrameIndexSDNode>(StackPtr.getNode());
      MachinePointerInfo MPI = MachinePointerInfo::getFixedStack(
          DAG.getMachineFunction(), FI->getIndex());
      SDValue St =
          DAG.getStore(DAG.getEntryNode(), dl, Src, StackPtr, MPI, Align(4));
      Bits = DAG.getExtLoad(ISD::SEXTLOAD, dl, MVT::i64, St, StackPtr, MPI,
                            MVT::i32, Align(4));
    }
    Bits = DAG.getNode(ISD::AND, dl, MVT::i64, Bits,
                       DAG.getConstant(0xFFFFFFFFULL, dl, MVT::i64));
    SDValue Abs = DAG.getNode(ISD::AND, dl, MVT::i64, Bits,
                              DAG.getConstant(0x7FFFFFFFULL, dl, MVT::i64));

    auto InRange = [&](SDValue V, uint64_t Lo, uint64_t Len) {
      SDValue Shifted =
          Lo ? DAG.getNode(ISD::SUB, dl, MVT::i64, V,
                           DAG.getConstant(Lo, dl, MVT::i64))
             : V;
      return DAG.getSetCC(dl, ResVT, Shifted,
                          DAG.getConstant(Len, dl, MVT::i64), ISD::SETULT);
    };
    SDValue Res;
    auto OrCond = [&](SDValue Cond) {
      Res = Res ? DAG.getNode(ISD::OR, dl, ResVT, Res, Cond) : Cond;
    };

    // Match common symmetric/combined masks first, then individual classes.
    if ((Test & fcFinite) == fcFinite) {
      OrCond(InRange(Abs, 0, 0x7F800000ULL));
      Test &= ~fcFinite;
    }
    if ((Test & fcNan) == fcNan) {
      OrCond(DAG.getSetCC(dl, ResVT, Abs,
                          DAG.getConstant(0x7F800000ULL, dl, MVT::i64),
                          ISD::SETUGT));
      Test &= ~fcNan;
    }
    if ((Test & fcZero) == fcZero) {
      OrCond(DAG.getSetCC(dl, ResVT, Abs, DAG.getConstant(0, dl, MVT::i64),
                          ISD::SETEQ));
      Test &= ~fcZero;
    }
    if ((Test & fcInf) == fcInf) {
      OrCond(DAG.getSetCC(dl, ResVT, Abs,
                          DAG.getConstant(0x7F800000ULL, dl, MVT::i64),
                          ISD::SETEQ));
      Test &= ~fcInf;
    }
    if ((Test & fcSubnormal) == fcSubnormal) {
      OrCond(InRange(Abs, 1, 0x007FFFFFULL));
      Test &= ~fcSubnormal;
    }
    if ((Test & fcNormal) == fcNormal) {
      OrCond(InRange(Abs, 0x00800000ULL, 0x7F000000ULL));
      Test &= ~fcNormal;
    }
    if (Test & fcPosZero)
      OrCond(DAG.getSetCC(dl, ResVT, Bits, DAG.getConstant(0, dl, MVT::i64),
                          ISD::SETEQ));
    if (Test & fcNegZero)
      OrCond(DAG.getSetCC(dl, ResVT, Bits,
                          DAG.getConstant(0x80000000ULL, dl, MVT::i64),
                          ISD::SETEQ));
    if (Test & fcPosInf)
      OrCond(DAG.getSetCC(dl, ResVT, Bits,
                          DAG.getConstant(0x7F800000ULL, dl, MVT::i64),
                          ISD::SETEQ));
    if (Test & fcNegInf)
      OrCond(DAG.getSetCC(dl, ResVT, Bits,
                          DAG.getConstant(0xFF800000ULL, dl, MVT::i64),
                          ISD::SETEQ));
    if (Test & fcPosSubnormal)
      OrCond(InRange(Bits, 1, 0x007FFFFFULL));
    if (Test & fcNegSubnormal)
      OrCond(InRange(Bits, 0x80000001ULL, 0x007FFFFFULL));
    if (Test & fcPosNormal)
      OrCond(InRange(Bits, 0x00800000ULL, 0x7F000000ULL));
    if (Test & fcNegNormal)
      OrCond(InRange(Bits, 0x80800000ULL, 0x7F000000ULL));
    if (Test & fcQNan)
      OrCond(DAG.getSetCC(dl, ResVT, Abs,
                          DAG.getConstant(0x7FC00000ULL, dl, MVT::i64),
                          ISD::SETUGE));
    if (Test & fcSNan)
      OrCond(InRange(Abs, 0x7F800001ULL, 0x003FFFFFULL));

    return Res;
  }
  case ISD::BF16_TO_FP: {
    // Shift the softened bf16 bits (held in an i64 GPR) into the top 16 bits
    // of an IEEE binary32 value without creating illegal i32 nodes.
    SDValue Src = Op.getOperand(0);
    if (Src.getValueType() != MVT::i64)
      Src = DAG.getAnyExtOrTrunc(Src, dl, MVT::i64);
    SDValue Shifted = DAG.getNode(ISD::SHL, dl, MVT::i64, Src,
                                  DAG.getConstant(16, dl, MVT::i64));
    SDValue F32;
    if (Subtarget.hasFIX()) {
      F32 = DAG.getNode(AlphaISD::ITOFS, dl, MVT::f32, Shifted);
    } else {
      SDValue StackPtr = DAG.CreateStackTemporary(MVT::f32, 4);
      auto *FI = cast<FrameIndexSDNode>(StackPtr.getNode());
      MachinePointerInfo MPI = MachinePointerInfo::getFixedStack(
          DAG.getMachineFunction(), FI->getIndex());
      SDValue St = DAG.getTruncStore(DAG.getEntryNode(), dl, Shifted, StackPtr,
                                     MPI, MVT::i32, Align(4));
      F32 = DAG.getLoad(MVT::f32, dl, St, StackPtr, MPI, Align(4));
    }
    EVT DstVT = Op.getValueType();
    if (DstVT != MVT::f32)
      return DAG.getNode(ISD::FP_EXTEND, dl, DstVT, F32);
    return F32;
  }
  case ISD::ADDRSPACECAST: {
    auto *ASC = cast<AddrSpaceCastSDNode>(Op);
    unsigned SrcAS = ASC->getSrcAddressSpace();
    unsigned DstAS = ASC->getDestAddressSpace();
    SDValue Src = Op.getOperand(0);
    EVT DstVT = Op.getValueType();
    // Address space 270 is signed 32-bit pointer (__ptr32 __sptr),
    // 271 is unsigned 32-bit pointer (__ptr32 __uptr), 272 is __ptr64.
    const DataLayout &DL = DAG.getDataLayout();
    unsigned SrcBits = DL.getPointerSizeInBits(SrcAS);
    unsigned DstBits = DL.getPointerSizeInBits(DstAS);
    if (Src.getValueType() == MVT::i32)
      Src = (SrcAS == 271) ? DAG.getNode(ISD::ZERO_EXTEND, dl, MVT::i64, Src)
                           : DAG.getNode(ISD::SIGN_EXTEND, dl, MVT::i64, Src);
    if (SrcBits == 32 && DstBits == 64) {
      if (SrcAS == 271)
        Src = DAG.getZeroExtendInReg(Src, dl, MVT::i32);
      else
        Src = signExtendI32(DAG, dl, Src);
    } else if (SrcBits == 64 && DstBits == 32) {
      if (DstAS == 271)
        Src = DAG.getZeroExtendInReg(Src, dl, MVT::i32);
      else
        Src = signExtendI32(DAG, dl, Src);
    } else if (SrcBits == 32 && DstBits == 32 && SrcAS != DstAS) {
      if (DstAS == 271)
        Src = DAG.getZeroExtendInReg(Src, dl, MVT::i32);
      else
        Src = signExtendI32(DAG, dl, Src);
    }
    if (DstVT == MVT::i32)
      return DAG.getNode(ISD::TRUNCATE, dl, MVT::i32, Src);
    return Src;
  }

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
  case ISD::FP_TO_UINT: {
    // Convert FP in [0, 2^64) to u64 using a single cvttq/svc on an input
    // shifted into [0, 2^63), avoiding hardware overflow traps for values in
    // [2^63, 2^64).
    SDValue Src = Op.getOperand(0);
    if (Src.getValueType() != MVT::f64)
      Src = DAG.getNode(ISD::FP_EXTEND, dl, MVT::f64, Src);
    SDValue Two63 = DAG.getConstantFP(9223372036854775808.0, dl, MVT::f64);
    SDValue IsLarge = DAG.getSetCC(dl, MVT::i64, Src, Two63, ISD::SETGE);
    SDValue Sub = DAG.getNode(ISD::FSUB, dl, MVT::f64, Src, Two63);
    SDValue Adj = DAG.getNode(ISD::SELECT, dl, MVT::f64, IsLarge, Sub, Src);
    SDValue Cvt = DAG.getNode(AlphaISD::CVTTQ_, dl, MVT::f64, Adj);
    SDValue IntVal = DAG.getNode(ISD::BITCAST, dl, MVT::i64, Cvt);
    SDValue HighBit = DAG.getNode(ISD::SHL, dl, MVT::i64, IsLarge,
                                  DAG.getConstant(63, dl, MVT::i64));
    return DAG.getNode(ISD::XOR, dl, MVT::i64, IntVal, HighBit);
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
    if (DAG.getMachineFunction().getTarget().getTargetTriple().isOSBinFormatCOFF())
      return lowerCOFFAddress(CPI, dl, DAG, Subtarget);

    SDValue Hi = DAG.getNode(AlphaISD::GPRelHi,  dl, MVT::i64, CPI,
                               DAG.getGLOBAL_OFFSET_TABLE(MVT::i64));
    SDValue Lo = DAG.getNode(AlphaISD::GPRelLo, dl, MVT::i64, CPI, Hi);
    return Lo;
  }
  case ISD::GlobalTLSAddress: {
    GlobalAddressSDNode *GSDN = cast<GlobalAddressSDNode>(Op);
    if (DAG.getTarget().useEmulatedTLS())
      return LowerToTLSEmulatedModel(GSDN, DAG);
    const GlobalValue *GV = GSDN->getGlobal();
    MachineFunction &MF = DAG.getMachineFunction();
    const Triple &TT = MF.getTarget().getTargetTriple();
    if (TT.isOSBinFormatCOFF()) {
      // Windows Alpha COFF implicit TLS:
      //   1. call_pal 0xab (Alpha32) / 0xae (Alpha64) -> $0 = TEB
      //   2. ThreadLocalStoragePointer = *(TEB + 0x2c [Alpha32] / 0x58 [Alpha64])
      //   3. TlsIndex = (int32_t)_tls_index
      //   4. TlsBase = ThreadLocalStoragePointer[TlsIndex]
      //   5. Addr = TlsBase + SECRELHI/SECRELLO(GV)
      const bool IsAlpha32 = Subtarget.isAlpha32();
      SDValue TEB = DAG.getNode(AlphaISD::RDTEB, dl, MVT::i64);
      SDValue TlsArraySlot =
          DAG.getNode(ISD::ADD, dl, MVT::i64, TEB,
                      DAG.getConstant(IsAlpha32 ? 0x2c : 0x58, dl, MVT::i64));
      SDValue TlsArray =
          loadPointer(DAG, dl, DAG.getEntryNode(), TlsArraySlot,
                      MachinePointerInfo());

      SDValue TlsIdxSym = DAG.getTargetExternalSymbol("_tls_index", MVT::i64);
      SDValue TlsIdxAddr = lowerCOFFAddress(TlsIdxSym, dl, DAG, Subtarget);
      SDValue TlsIdx = DAG.getExtLoad(ISD::SEXTLOAD, dl, MVT::i64,
                                      DAG.getEntryNode(), TlsIdxAddr,
                                      MachinePointerInfo(), MVT::i32);
      SDValue ScaledIdx =
          DAG.getNode(ISD::SHL, dl, MVT::i64, TlsIdx,
                      DAG.getConstant(IsAlpha32 ? 2 : 3, dl, MVT::i64));
      SDValue TlsSlotPtr =
          DAG.getNode(ISD::ADD, dl, MVT::i64, TlsArray, ScaledIdx);
      SDValue TlsBase = loadPointer(DAG, dl, TlsArray.getValue(1), TlsSlotPtr,
                                    MachinePointerInfo());
      SDValue GA =
          DAG.getTargetGlobalAddress(GV, dl, MVT::i64, GSDN->getOffset());
      SDValue Hi = DAG.getNode(AlphaISD::SecRelHi, dl, MVT::i64, GA, TlsBase);
      return DAG.getNode(AlphaISD::SecRelLo, dl, MVT::i64, GA, Hi);
    }
    if (!TT.isOSBinFormatELF()) {
      DAG.getContext()->diagnose(DiagnosticInfoUnsupported(
          MF.getFunction(), "Alpha TLS is unsupported for this object format",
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
      SDValue ImpAddr = lowerCOFFAddress(ImpGA, dl, DAG, Subtarget);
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
    if (IsCOFF)
      return lowerCOFFAddress(GA, dl, DAG, Subtarget);
    if (GV->hasLocalLinkage()) {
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
            .isOSBinFormatCOFF())
      return lowerCOFFAddress(ES, dl, DAG, Subtarget);
    return DAG.getNode(AlphaISD::RelLit, dl, MVT::i64, ES,
                       DAG.getGLOBAL_OFFSET_TABLE(MVT::i64));
  }
  case ISD::BlockAddress: {
    const auto *BAN = cast<BlockAddressSDNode>(Op);
    SDValue BA = DAG.getTargetBlockAddress(BAN->getBlockAddress(), MVT::i64,
                                           BAN->getOffset());
    if (DAG.getMachineFunction().getTarget().getTargetTriple()
            .isOSBinFormatCOFF())
      return lowerCOFFAddress(BA, dl, DAG, Subtarget);
    SDValue Hi = DAG.getNode(AlphaISD::GPRelHi, dl, MVT::i64, BA,
                             DAG.getGLOBAL_OFFSET_TABLE(MVT::i64));
    return DAG.getNode(AlphaISD::GPRelLo, dl, MVT::i64, BA, Hi);
  }

  case ISD::TRAPPING_SDIV:
  case ISD::TRAPPING_UDIV:
  case ISD::TRAPPING_SREM:
  case ISD::TRAPPING_UREM: {
    SDValue Chain = Op.getOperand(0);
    SDValue LHS = Op.getOperand(1);
    SDValue RHS = Op.getOperand(2);
    unsigned Opc = Op.getOpcode();
    bool IsCOFF = DAG.getMachineFunction().getTarget().getTargetTriple()
                      .isOSBinFormatCOFF();
    if (IsCOFF) {
      RTLIB::Libcall LC = Opc == ISD::TRAPPING_SDIV   ? RTLIB::SDIV_I64
                          : Opc == ISD::TRAPPING_UDIV ? RTLIB::UDIV_I64
                          : Opc == ISD::TRAPPING_SREM ? RTLIB::SREM_I64
                                                      : RTLIB::UREM_I64;
      MakeLibCallOptions CallOptions;
      auto [Res, OutChain] =
          makeLibCall(DAG, LC, MVT::i64, {LHS, RHS}, CallOptions, dl, Chain);
      return DAG.getMergeValues({Res, OutChain}, dl);
    }
    const char *OpStr = Opc == ISD::TRAPPING_SDIV   ? "__divq"
                        : Opc == ISD::TRAPPING_UDIV ? "__divqu"
                        : Opc == ISD::TRAPPING_SREM ? "__remq"
                                                    : "__remqu";
    SDValue Addr = DAG.getExternalSymbol(OpStr, MVT::i64);
    SDValue Res = DAG.getNode(AlphaISD::DivCall, dl, MVT::i64, Addr, LHS, RHS);
    return DAG.getMergeValues({Res, Chain}, dl);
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
      // On Windows COFF, _OtsDivide64/_OtsRemainder64 follow the standard C
      // calling convention; emit a standard libcall so it gets proper
      // CALLSEQ_START/CALLSEQ_END bracketing and direct BSR.
      if (IsCOFF) {
        RTLIB::Libcall LC = RTLIB::UNKNOWN_LIBCALL;
        switch (Op.getOpcode()) {
        case ISD::SDIV: LC = RTLIB::SDIV_I64; break;
        case ISD::UDIV: LC = RTLIB::UDIV_I64; break;
        case ISD::SREM: LC = RTLIB::SREM_I64; break;
        case ISD::UREM: LC = RTLIB::UREM_I64; break;
        default: llvm_unreachable("unexpected div/rem opcode");
        }
        MakeLibCallOptions CallOptions;
        return makeLibCall(DAG, LC, MVT::i64,
                           {Op.getOperand(0), Op.getOperand(1)}, CallOptions,
                           dl)
            .first;
      }
      const char *opstr = nullptr;
      switch (Op.getOpcode()) {
      case ISD::UREM:
        opstr = "__remqu";
        break;
      case ISD::SREM:
        opstr = "__remq";
        break;
      case ISD::UDIV:
        opstr = "__divqu";
        break;
      case ISD::SDIV:
        opstr = "__divq";
        break;
      }
      SDValue Tmp1 = Op.getOperand(0),
        Tmp2 = Op.getOperand(1),
        Addr = DAG.getExternalSymbol(opstr, MVT::i64);
      return DAG.getNode(AlphaISD::DivCall, dl, MVT::i64, Addr, Tmp1, Tmp2);
    }
    break;

  case ISD::STACKRESTORE: {
    // Ensure saved 32-bit stack pointers are canonically sign-extended into $30.
    SDValue Chain = Op.getOperand(0);
    SDValue NewSP = signExtendI32(DAG, dl, Op.getOperand(1));
    return DAG.getCopyToReg(Chain, dl, Alpha::R30, NewSP);
  }

  case ISD::VAARG: {
    SDValue Chain, DataPtr;
    LowerVAARG(Op.getNode(), Chain, DataPtr, DAG);
    if (Op.getValueType() == MVT::f32) {
      // FP argument registers $f16-$f21 are spilled as 64-bit T-floating
      // doubles (stt) 48 bytes below base; stack slots hold 32-bit floats.
      SDValue VAListP = Op.getOperand(1);
      const Value *VAListS = cast<SrcValueSDNode>(Op.getOperand(2))->getValue();
      unsigned PointerBytes = has32BitPointers(DAG) ? 4 : 8;
      SDValue OffsetP = DAG.getNode(ISD::ADD, dl, MVT::i64, VAListP,
                                    DAG.getConstant(PointerBytes, dl, MVT::i64));
      SDValue NextOff = DAG.getExtLoad(
          ISD::SEXTLOAD, dl, MVT::i64, Chain, OffsetP,
          MachinePointerInfo(VAListS, PointerBytes), MVT::i32);
      Chain = NextOff.getValue(1);
      // NextOff was already advanced by 8 in LowerVAARG, so <= 48 means the
      // argument came from the FP register save area (double slot).
      SDValue InFPRegs = DAG.getSetCC(dl, MVT::i64, NextOff,
                                      DAG.getConstant(8 * 6, dl, MVT::i64),
                                      ISD::SETULE);
      SDValue LoadF64 =
          DAG.getLoad(MVT::f64, dl, Chain, DataPtr, MachinePointerInfo());
      SDValue LoadF32 =
          DAG.getLoad(MVT::f32, dl, Chain, DataPtr, MachinePointerInfo());
      SDValue FromF64 = DAG.getNode(ISD::FP_ROUND, dl, MVT::f32, LoadF64,
                                    DAG.getIntPtrConstant(0, dl, /*isTarget=*/true));
      SDValue Res = DAG.getNode(ISD::SELECT, dl, MVT::f32, InFPRegs, FromF64,
                                LoadF32);
      SDValue OutChain =
          DAG.getNode(ISD::TokenFactor, dl, MVT::Other, LoadF64.getValue(1),
                      LoadF32.getValue(1));
      return DAG.getMergeValues({Res, OutChain}, dl);
    }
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
      // Return the current function or funclet's unaligned establisher frame
      // (incoming $30 = CFA). Marked as funclet-entry-SP so funclets resolve
      // against their own $30 rather than the parent's $15.
      auto *FuncInfo = MF.getInfo<AlphaMachineFunctionInfo>();
      int FI = FuncInfo->getWinEHFrameAddrFI();
      if (FI == INT_MAX) {
        FI = MF.getFrameInfo().CreateFixedObject(8, 0, /*IsImmutable=*/true);
        MF.getFrameInfo().setIsFuncletEntrySPObjectIndex(FI, true);
        FuncInfo->setWinEHFrameAddrFI(FI);
      }
      return DAG.getFrameIndex(FI, MVT::i64);
    }
    return DAG.getCopyFromReg(DAG.getEntryNode(), dl, Alpha::R15, MVT::i64);
  }
  case ISD::SPONENTRY: {
    MachineFunction &MF = DAG.getMachineFunction();
    auto *FuncInfo = MF.getInfo<AlphaMachineFunctionInfo>();
    int FI = FuncInfo->getWinEHSPOnEntryFI();
    if (FI == INT_MAX) {
      FI = MF.getFrameInfo().CreateFixedObject(8, 0, /*IsImmutable=*/true);
      MF.getFrameInfo().setIsFuncletEntrySPObjectIndex(FI, true);
      FuncInfo->setWinEHSPOnEntryFI(FI);
    }
    return DAG.getFrameIndex(FI, MVT::i64);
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
    // parent's frame alignment (AlphaFrameLowering, isRealigned), published
    // via WinException's $parent_frame_offset (= 0) and $parent_frame_align_mask.
    SDValue EstablisherFrame = N->getOperand(2);
    auto *GSD = dyn_cast<GlobalAddressSDNode>(N->getOperand(1));
    auto *Fn = dyn_cast_or_null<Function>(GSD ? GSD->getGlobal() : nullptr);
    if (!Fn || !Fn->hasPersonalityFn() ||
        classifyEHPersonality(Fn->getPersonalityFn()) !=
            EHPersonality::MSVC_TableSEH)
      return EstablisherFrame;
    EVT VT = N->getValueType(0);
    SDValue Frame = VT == MVT::i64 ? EstablisherFrame
                                   : DAG.getNode(ISD::ANY_EXTEND, dl, MVT::i64,
                                                 EstablisherFrame);
    SDValue Addr = lowerWinEHRecoverFP(DAG, dl, Fn, Frame);
    return VT == MVT::i64 ? Addr : DAG.getNode(ISD::TRUNCATE, dl, VT, Addr);
  }
  default:
    return SDValue();
  }
}

std::pair<const char *, SDValue>
AlphaTargetLowering::getWinSEHLocalUnwindCallInfo(SelectionDAG &DAG,
                                                  const SDLoc &DL) const {
  MachineFunction &MF = DAG.getMachineFunction();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  MFI.setFrameAddressIsTaken(true);
  auto *FuncInfo = MF.getInfo<AlphaMachineFunctionInfo>();
  int FI = FuncInfo->getWinEHLocalUnwindFI();
  if (FI == INT_MAX) {
    FI = MFI.CreateFixedObject(8, 0, /*IsImmutable=*/true);
    FuncInfo->setWinEHLocalUnwindFI(FI);
  }
  return {"__jump_unwind", DAG.getFrameIndex(FI, MVT::i64)};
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
  if (N->getOpcode() == ISD::BITCAST) {
    // Only custom-lower f32 -> i32 via FIX ftois; leave all other i32 bitcasts
    // (such as vector-to-i32) with empty Results so DAGTypeLegalizer uses its
    // standard PromoteIntRes_BITCAST path instead of falling into LowerVAARG.
    if (Subtarget.hasFIX() && N->getValueType(0) == MVT::i32 &&
        N->getOperand(0).getValueType() == MVT::f32) {
      SDValue Move =
          DAG.getNode(AlphaISD::FTOIS, dl, MVT::i64, N->getOperand(0));
      Move = DAG.getNode(ISD::AssertSext, dl, MVT::i64, Move,
                         DAG.getValueType(MVT::i32));
      Results.push_back(DAG.getNode(ISD::TRUNCATE, dl, MVT::i32, Move));
    }
    return;
  }
  if (N->getOpcode() == ISD::ADDRSPACECAST) {
    if (SDValue V = LowerOperation(SDValue(N, 0), DAG))
      Results.push_back(V);
    return;
  }
  if (N->getOpcode() == ISD::DYNAMIC_STACKALLOC) {
    // Promote i32 DYNAMIC_STACKALLOC (Alpha32 p:32:32) to i64 so
    // lowerDYNAMIC_STACKALLOC runs uniformly on 64-bit SP ($30).
    SDValue Size = N->getOperand(1);
    if (Size.getValueType() == MVT::i32)
      Size = DAG.getNode(ISD::ZERO_EXTEND, dl, MVT::i64, Size);
    SDValue NewOp = DAG.getNode(ISD::DYNAMIC_STACKALLOC, dl,
                                DAG.getVTList(MVT::i64, MVT::Other),
                                N->getOperand(0), Size, N->getOperand(2));
    if (SDValue Lowered = lowerDYNAMIC_STACKALLOC(NewOp, DAG))
      NewOp = Lowered;
    Results.push_back(DAG.getNode(ISD::TRUNCATE, dl, MVT::i32, NewOp.getValue(0)));
    Results.push_back(NewOp.getValue(1));
    return;
  }
  assert(N->getValueType(0) == MVT::i32 &&
         N->getOpcode() == ISD::VAARG &&
         "Unknown node to custom promote!");
  if (N->getOpcode() != ISD::VAARG)
    return;

  SDValue Chain, DataPtr;
  LowerVAARG(N, Chain, DataPtr, DAG);
  SDValue Res = DAG.getLoad(N->getValueType(0), dl, Chain, DataPtr,
                            MachinePointerInfo());
  Results.push_back(Res);
  Results.push_back(SDValue(Res.getNode(), 1));
}

SDValue AlphaTargetLowering::PerformDAGCombine(SDNode *N,
                                               DAGCombinerInfo &DCI) const {
  SelectionDAG &DAG = DCI.DAG;
  SDLoc DL(N);

  switch (N->getOpcode()) {
  default:
    break;
  case ISD::LOAD: {
    auto *LD = cast<LoadSDNode>(N);
    unsigned AS = LD->getAddressSpace();
    if ((AS == 270 || AS == 271) && !LD->isIndexed() &&
        LD->getBasePtr().getValueType() != MVT::i64) {
      SDValue Cast = DAG.getNode(AS == 271 ? ISD::ZERO_EXTEND : ISD::SIGN_EXTEND,
                                 DL, MVT::i64, LD->getBasePtr());
      if (LD->getExtensionType() == ISD::NON_EXTLOAD)
        return DAG.getLoad(LD->getValueType(0), DL, LD->getChain(), Cast,
                           LD->getMemOperand());
      return DAG.getExtLoad(LD->getExtensionType(), DL, LD->getValueType(0),
                            LD->getChain(), Cast, LD->getMemoryVT(),
                            LD->getMemOperand());
    }
    return SDValue();
  }
  case ISD::STORE: {
    auto *ST = cast<StoreSDNode>(N);
    unsigned AS = ST->getAddressSpace();
    if ((AS == 270 || AS == 271) && !ST->isIndexed() &&
        ST->getBasePtr().getValueType() != MVT::i64) {
      SDValue Cast = DAG.getNode(AS == 271 ? ISD::ZERO_EXTEND : ISD::SIGN_EXTEND,
                                 DL, MVT::i64, ST->getBasePtr());
      if (ST->isTruncatingStore())
        return DAG.getTruncStore(ST->getChain(), DL, ST->getValue(), Cast,
                                 ST->getMemoryVT(), ST->getMemOperand());
      return DAG.getStore(ST->getChain(), DL, ST->getValue(), Cast,
                          ST->getMemOperand());
    }
    return SDValue();
  }
  case ISD::ATOMIC_LOAD: {
    auto *AN = cast<AtomicSDNode>(N);
    unsigned AS = AN->getAddressSpace();
    if ((AS == 270 || AS == 271) &&
        AN->getBasePtr().getValueType() != MVT::i64) {
      SDValue Cast = DAG.getNode(AS == 271 ? ISD::ZERO_EXTEND : ISD::SIGN_EXTEND,
                                 DL, MVT::i64, AN->getBasePtr());
      return DAG.getAtomicLoad(AN->getExtensionType(), DL, AN->getMemoryVT(),
                               AN->getValueType(0), AN->getChain(), Cast,
                               AN->getMemOperand());
    }
    return SDValue();
  }
  case ISD::ATOMIC_STORE: {
    auto *AN = cast<AtomicSDNode>(N);
    unsigned AS = AN->getAddressSpace();
    if ((AS == 270 || AS == 271) &&
        AN->getBasePtr().getValueType() != MVT::i64) {
      SDValue Cast = DAG.getNode(AS == 271 ? ISD::ZERO_EXTEND : ISD::SIGN_EXTEND,
                                 DL, MVT::i64, AN->getBasePtr());
      return DAG.getAtomic(ISD::ATOMIC_STORE, DL, AN->getMemoryVT(),
                           AN->getChain(), AN->getVal(), Cast,
                           AN->getMemOperand());
    }
    return SDValue();
  }
  case ISD::ADDRSPACECAST: {
    if (!DCI.isBeforeLegalize())
      return SDValue();
    auto *ASC = cast<AddrSpaceCastSDNode>(N);
    unsigned SrcAS = ASC->getSrcAddressSpace();
    SDValue Src = N->getOperand(0);
    if ((SrcAS == 270 || SrcAS == 271) && Src.getValueType() == MVT::i32 &&
        N->getValueType(0) == MVT::i64)
      return DAG.getNode(SrcAS == 271 ? ISD::ZERO_EXTEND : ISD::SIGN_EXTEND, DL,
                         MVT::i64, Src);
    return SDValue();
  }
  case ISD::BITCAST:
    if (Subtarget.hasFIX()) {
      EVT DstVT = N->getValueType(0);
      SDValue Src = N->getOperand(0);
      EVT SrcVT = Src.getValueType();
      if (DstVT == MVT::i32 && SrcVT == MVT::f32) {
        SDValue Move = DAG.getNode(AlphaISD::FTOIS, DL, MVT::i64, Src);
        Move = DAG.getNode(ISD::AssertSext, DL, MVT::i64, Move,
                           DAG.getValueType(MVT::i32));
        return DAG.getNode(ISD::TRUNCATE, DL, MVT::i32, Move);
      }
      if (DstVT == MVT::f32 && SrcVT == MVT::i32) {
        SDValue Ext = DAG.getNode(ISD::ANY_EXTEND, DL, MVT::i64, Src);
        return DAG.getNode(AlphaISD::ITOFS, DL, MVT::f32, Ext);
      }
    }
    return SDValue();
  }

  return SDValue();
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
      return VT == MVT::f32 ? std::make_pair(0U, &Alpha::F4RCRegClass)
                            : std::make_pair(0U, &Alpha::F8RCRegClass);
    }
  }
  if (Constraint.size() >= 3 && Constraint.front() == '{' &&
      Constraint.back() == '}') {
    StringRef Name = Constraint.slice(1, Constraint.size() - 1);
    if (Name.starts_with("$"))
      Name = Name.drop_front();

    static constexpr MCPhysReg GPRs[32] = {
        Alpha::R0,  Alpha::R1,  Alpha::R2,  Alpha::R3,  Alpha::R4,  Alpha::R5,
        Alpha::R6,  Alpha::R7,  Alpha::R8,  Alpha::R9,  Alpha::R10, Alpha::R11,
        Alpha::R12, Alpha::R13, Alpha::R14, Alpha::R15, Alpha::R16, Alpha::R17,
        Alpha::R18, Alpha::R19, Alpha::R20, Alpha::R21, Alpha::R22, Alpha::R23,
        Alpha::R24, Alpha::R25, Alpha::R26, Alpha::R27, Alpha::R28, Alpha::R29,
        Alpha::R30, Alpha::R31};
    static constexpr MCPhysReg FPRs[32] = {
        Alpha::F0,  Alpha::F1,  Alpha::F2,  Alpha::F3,  Alpha::F4,  Alpha::F5,
        Alpha::F6,  Alpha::F7,  Alpha::F8,  Alpha::F9,  Alpha::F10, Alpha::F11,
        Alpha::F12, Alpha::F13, Alpha::F14, Alpha::F15, Alpha::F16, Alpha::F17,
        Alpha::F18, Alpha::F19, Alpha::F20, Alpha::F21, Alpha::F22, Alpha::F23,
        Alpha::F24, Alpha::F25, Alpha::F26, Alpha::F27, Alpha::F28, Alpha::F29,
        Alpha::F30, Alpha::F31};

    unsigned RegNo = 0;
    if (!Name.getAsInteger(10, RegNo) && RegNo < 32)
      return std::make_pair(GPRs[RegNo], &Alpha::GPRCRegClass);
    if ((Name.starts_with("r") || Name.starts_with("R")) &&
        !Name.drop_front().getAsInteger(10, RegNo) && RegNo < 32)
      return std::make_pair(GPRs[RegNo], &Alpha::GPRCRegClass);
    if ((Name.starts_with("f") || Name.starts_with("F")) &&
        !Name.drop_front().getAsInteger(10, RegNo) && RegNo < 32)
      return std::make_pair(FPRs[RegNo], VT == MVT::f32
                                             ? &Alpha::F4RCRegClass
                                             : &Alpha::F8RCRegClass);

    unsigned ABIReg = StringSwitch<unsigned>(Name.lower())
                          .Case("v0", Alpha::R0)
                          .Case("t0", Alpha::R1)
                          .Case("t1", Alpha::R2)
                          .Case("t2", Alpha::R3)
                          .Case("t3", Alpha::R4)
                          .Case("t4", Alpha::R5)
                          .Case("t5", Alpha::R6)
                          .Case("t6", Alpha::R7)
                          .Case("t7", Alpha::R8)
                          .Case("s0", Alpha::R9)
                          .Case("s1", Alpha::R10)
                          .Case("s2", Alpha::R11)
                          .Case("s3", Alpha::R12)
                          .Case("s4", Alpha::R13)
                          .Case("s5", Alpha::R14)
                          .Cases({"s6", "fp"}, Alpha::R15)
                          .Case("a0", Alpha::R16)
                          .Case("a1", Alpha::R17)
                          .Case("a2", Alpha::R18)
                          .Case("a3", Alpha::R19)
                          .Case("a4", Alpha::R20)
                          .Case("a5", Alpha::R21)
                          .Case("t8", Alpha::R22)
                          .Case("t9", Alpha::R23)
                          .Case("t10", Alpha::R24)
                          .Case("t11", Alpha::R25)
                          .Case("ra", Alpha::R26)
                          .Cases({"t12", "pv"}, Alpha::R27)
                          .Case("at", Alpha::R28)
                          .Case("gp", Alpha::R29)
                          .Case("sp", Alpha::R30)
                          .Case("zero", Alpha::R31)
                          .Default(0);
    if (ABIReg)
      return std::make_pair(ABIReg, &Alpha::GPRCRegClass);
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

  // Integer-conditioned FP select on pre-EV6 CPUs without FIX (itoft):
  //   bne $cond, SinkMBB
  // FalseMBB:
  //   (falls through to SinkMBB)
  // SinkMBB:
  //   $dst = PHI [$T, ThisMBB], [$F, FalseMBB]
  assert((MI.getOpcode() == Alpha::SELECT_I_F4 ||
          MI.getOpcode() == Alpha::SELECT_I_F8) &&
         "Unexpected instr type to insert");

  const TargetInstrInfo *TII = BB->getParent()->getSubtarget().getInstrInfo();
  const BasicBlock *LLVM_BB = BB->getBasicBlock();
  DebugLoc DL = MI.getDebugLoc();
  MachineFunction *MF = BB->getParent();
  MachineFunction::iterator InsertPt = std::next(BB->getIterator());

  MachineBasicBlock *FalseMBB = MF->CreateMachineBasicBlock(LLVM_BB);
  MachineBasicBlock *SinkMBB = MF->CreateMachineBasicBlock(LLVM_BB);
  MF->insert(InsertPt, FalseMBB);
  MF->insert(InsertPt, SinkMBB);

  SinkMBB->splice(SinkMBB->begin(), BB, std::next(MI.getIterator()), BB->end());
  SinkMBB->transferSuccessorsAndUpdatePHIs(BB);

  Register Dst = MI.getOperand(0).getReg();
  Register Cond = MI.getOperand(1).getReg();
  Register TrueVal = MI.getOperand(2).getReg();
  Register FalseVal = MI.getOperand(3).getReg();

  BuildMI(BB, DL, TII->get(Alpha::COND_BRANCH_I))
      .addImm(Alpha::BNE)
      .addReg(Cond)
      .addMBB(SinkMBB);
  BB->addSuccessor(FalseMBB);
  BB->addSuccessor(SinkMBB);
  FalseMBB->addSuccessor(SinkMBB);

  BuildMI(*SinkMBB, SinkMBB->begin(), DL, TII->get(TargetOpcode::PHI), Dst)
      .addReg(TrueVal)
      .addMBB(BB)
      .addReg(FalseVal)
      .addMBB(FalseMBB);

  MI.eraseFromParent();
  return SinkMBB;
}

TargetLowering::AtomicExpansionKind
AlphaTargetLowering::shouldExpandAtomicRMWInIR(
    const AtomicRMWInst *AI) const {
  unsigned Size = AI->getType()->getPrimitiveSizeInBits();
  if (Size == 32 || Size == 64) {
    switch (AI->getOperation()) {
    case AtomicRMWInst::Add:
    case AtomicRMWInst::Sub:
    case AtomicRMWInst::And:
    case AtomicRMWInst::Or:
    case AtomicRMWInst::Xor:
    case AtomicRMWInst::Nand:
    case AtomicRMWInst::Xchg:
    case AtomicRMWInst::Min:
    case AtomicRMWInst::Max:
    case AtomicRMWInst::UMin:
    case AtomicRMWInst::UMax:
      return AtomicExpansionKind::None;
    default:
      break;
    }
  }
  return AtomicExpansionKind::CmpXChg;
}

TargetLowering::AtomicExpansionKind
AlphaTargetLowering::shouldExpandAtomicStoreInIR(const StoreInst *SI) const {
  if (!Subtarget.hasBWX() &&
      SI->getValueOperand()->getType()->getPrimitiveSizeInBits() < 32)
    return AtomicExpansionKind::Expand;
  return AtomicExpansionKind::None;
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
