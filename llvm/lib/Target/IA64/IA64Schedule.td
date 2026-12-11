//===-- IA64Schedule.td - IA-64 Scheduling Models ----------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Complete LLVM MCSchedModel descriptions (CompleteModel = 1) for all five
// generations of the Intel Itanium (IA-64) in-order EPIC processor family:
//   - Itanium 1 (Merced):               6-wide (2 bundles/cyc), 2M+2I+2F+3B
//   - Itanium 2 (McKinley / Madison):   6-wide (2 bundles/cyc), 4M+2I+2F+3B
//   - Itanium 2 9000/9100 (Montecito):  6-wide (2 bundles/cyc), 4M+2I+2F+3B
//   - Itanium 9300 (Tukwila):           6-wide (2 bundles/cyc), 4M+2I+2F+3B
//   - Itanium 9500 (Poulson / Kittson): 12-wide (4 bundles/cyc),
//                                       2M+2I+2A+2F+3B+1N (6 ALU ports)
//
// Derived from Intel Itanium Processor Reference Manuals:
//   - Itanium 1 (Doc 245473-003)
//   - Itanium 2 (Doc 251110) and McNairy & Soltis (IEEE Micro 2003)
//   - Itanium 9100 / 9300 Series (Doc 323602-001, Tables 2-2..2-7)
//   - Itanium 9500 Series (Doc 327132-001, Tables 2-2..2-26)
//
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// Target-Wide SchedWrite & SchedRead Definitions
//===----------------------------------------------------------------------===//

// Integer ALU & compare writes (A-unit: M or I, or A on Poulson).
def WriteALU      : SchedWrite; // A1/A3/A4/A5: add, sub, and, or, xor, adds, addl
def WriteShlAdd   : SchedWrite; // A2: shladd, shladdp4
def WriteMMALU    : SchedWrite; // A9/A10: padd, psub, pavg, pcmp, pshladd2, pshradd2
def WriteCmp      : SchedWrite; // A6-A8: cmp, cmp4 (primary predicate def)
def WriteCmp2     : SchedWrite; // Secondary predicate def (0 uops, 0 resources)

// Integer I-unit writes (modeling I0 vs I1 asymmetry across generations).
def WriteCmpI     : SchedWrite; // I16/I17/I30: tbit, tnat, tf (I0-only on It1/It2)
def WriteShift    : SchedWrite; // I29: sxt1/2/4, zxt1/2/4 (symmetric I0/I1)
def WriteShiftI0  : SchedWrite; // I10-I15: shrp, extr, dep, dep.z (I0-only on It1/It2)
def WritePopcnt   : SchedWrite; // I9: popcnt, clz (I0-only on It1/It2, Lat=2)
def WriteBitCnt   : SchedWrite; // I29: czx1/2.{l,r} (Lat=1 It1-9300, Lat=2 Poulson)
def WriteShiftVar : SchedWrite; // I3-I8, op7: shl/shr/mux/pack/unpack/mix/pmin/pmax
def WriteMul      : SchedWrite; // I1/I2, op7: pmpy2, pmpyshr2, mpy4, mpyshl4 (I0-only)
def WriteMovToBr  : SchedWrite; // I21: mov b1 = r2 (I0-only It1-9300, I0/I1 Poulson)
def WriteMovFromBr: SchedWrite; // I22: mov r1 = b2 (I0-only on all models)

// Memory M-unit writes (modeling M0/M1/M2/M3 asymmetry).
def WriteLoad       : SchedWrite; // M1-M3: integer L1D loads (M0,M1)
def WriteLoadFill   : SchedWrite; // M1-M3: ld8.fill (M0,M1; 2 cyc on Poulson)
def WriteCheckLoad  : SchedWrite; // M1-M3: ld*.c.* ALAT check load (0-cyc hit forwarding)
def WriteAdr        : SchedWrite; // Post-increment base writeback (0 uops, 0 res)
def WriteStore      : SchedWrite; // M4-M5: integer stores (M2,M3 It2-9300; M0,M1 Poulson)
def WriteAtomic     : SchedWrite; // M16-M17: cmpxchg, xchg, fetchadd, cmp8xchg16, ld16 (M2,M3 It2-9300)
def WriteFPLoad     : SchedWrite; // M6-M8: non-advanced FP loads (M0-M3 It2-9300; M0,M1 Poulson)
def WriteFPLoadPair : SchedWrite; // M11-M12 & ldf*.a/.sa (M0,M1 on It2-9300)
def WriteFPCheckLoad: SchedWrite; // M6-M8: ldf*.c.* ALAT FP check load (0-cyc hit forwarding)
def WriteFPLoad2    : SchedWrite; // Secondary FP def of ldfp* pair (0 uops, 0 res)
def WriteFPStore    : SchedWrite; // M9-M10: FP stores (M2,M3 It2-9300; M0,M1 Poulson)
def WriteGetf       : SchedWrite; // M19: getf.{sig,exp,s,d} (M2-only It2-9300; M0,M1 Poulson)
def WriteSetf       : SchedWrite; // M18: setf.{sig,exp,s,d} (M2,M3 It2-9300; M0,M1 Poulson)
def WriteAlloc      : SchedWrite; // M34: alloc (M2-only It2-9300 Lat=2; M0-only It1/Poulson)

// Floating-point F-unit writes.
def WriteFMAC     : SchedWrite; // F1 (fma/fms/fnma), F10 (fcvt)
def WriteXMA      : SchedWrite; // F2: xma.{l,h,hu} (7 cyc It1, 4 cyc It2-9300, 6 cyc Poulson)
def WriteFPMisc   : SchedWrite; // F3 (fselect), F8 (fmin/fmax), F9 (fmerge/flog)
def WriteFPCmp    : SchedWrite; // F4 (fcmp), F5 (fclass) (primary predicate def)
def WriteFPCmp2   : SchedWrite; // Secondary FP predicate def (0 uops, 0 res)
def WriteFPRec    : SchedWrite; // F6 (frcpa), F7 (frsqrta) (primary FR def)

// Branch, extended-slot, system, and NOP writes.
def WriteBr       : SchedWrite; // B1-B5, X3-X4: branches, calls, returns
def WriteMovl     : SchedWrite; // X2: movl (occupies L+X slots in MLX bundle)
def WriteSys      : SchedWrite; // M0-only: mf, srlz, flushrs, loadrs, itc, itr, indirect mov
def WriteSysM2    : SchedWrite; // M2-only (It2-9300) / M0-only (It1/Poulson): mov.m ar/cr/psr, probe, fc, ptc
def WriteSysMLd   : SchedWrite; // M0,M1 (It2-9300): chk.a, invala, invala.e
def WriteSysMSt   : SchedWrite; // M2,M3 (It2-9300): chk.s.m, chk.s FP
def WriteLFetch   : SchedWrite; // M13-M15: lfetch* (M0-M3 It2-9300; M0,M1 Poulson)
def WriteSysI     : SchedWrite; // I-unit system/AR/PR/IP/chk.s.i/break.i (I0-only)
def WriteSysF     : SchedWrite; // F-unit status/check/break (fsetc/fclrf/fchkf/break.f)
def WriteSysB     : SchedWrite; // B-unit system ops (cover/clrrrb/rfi/bsw/epc/break.b)
def WriteNop      : SchedWrite; // nop.{m,i,f,b,x}, hint.*, brp.*

// Multi-instruction CodeGen pseudo writes (accurate PreRA/PostRA latencies).
def WritePseudoMul      : SchedWrite; // PSEUDO_MUL{,H,HU}64 (setf + xma + getf)
def WritePseudoDiv      : SchedWrite; // PSEUDO_{S,U}{DIV,REM}64, PSEUDO_{FDIV,FSQRT}_{S,D}
def WritePseudoSelect   : SchedWrite; // PSEUDO_SELECT_GR
def WritePseudoSelectFP : SchedWrite; // PSEUDO_SELECT_FR
def WritePseudoAddr     : SchedWrite; // PSEUDO_LOAD_GLOBAL_ADDR / PSEUDO_LOAD_FPTR
def WritePseudoSpill    : SchedWrite; // PSEUDO_ST{8,8_SPILL,BR,PR}_FI
def WritePseudoFill     : SchedWrite; // PSEUDO_LD{8,8_FILL,BR,PR}_FI
def WritePseudoFSpill   : SchedWrite; // PSEUDO_STF_SPILL_FI
def WritePseudoFFill    : SchedWrite; // PSEUDO_LDF_FILL_FI

// Operand read-advance classes for IA-64 pipeline bypasses & cross-domain stalls.
def ReadBrPred  : SchedRead; // Branch qualifying predicate (0-cyc cmp/tbit->br, 1/2-cyc fcmp->br)
def ReadBrReg   : SchedRead; // Branch target BR operand (0-cyc mov b->br)
def ReadMemAddr : SchedRead; // Memory base address r3 (+1 ld->MADDR, +2 MM->MADDR, etc.)
def ReadMM      : SchedRead; // Multimedia operand consumer (getf->MM cross-domain delay)

//===----------------------------------------------------------------------===//
// 1. Intel Itanium 1 (Merced) — 6-Wide In-Order EPIC (2M + 2I + 2F + 3B)
//===----------------------------------------------------------------------===//

def Itanium1Model : SchedMachineModel {
  let IssueWidth = 6;        // 2 bundles (6 syllables) per cycle.
  let MicroOpBufferSize = 0; // Strictly in-order EPIC pipeline.
  let LoadLatency = 2;       // 2-cycle L1D integer load latency on Merced.
  let HighLatency = 9;       // 9-cycle L2D FP load / setf latency.
  let MispredictPenalty = 9; // 10-stage pipeline branch misprediction penalty.
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

let SchedModel = Itanium1Model in {
  let BufferSize = 0 in {
    def It1UnitM0 : ProcResource<1>; // M0 (all M ops + M0-only sys/atomic/alloc/getf)
    def It1UnitM1 : ProcResource<1>; // M1 (loads, stores, int ALU)
    def It1UnitI0 : ProcResource<1>; // I0 (all I ops + I0-only shift/mul/test/mov)
    def It1UnitI1 : ProcResource<1>; // I1 (int ALU, var shifts)
    def It1UnitF0 : ProcResource<1>; // F0 (FMAC, XMA, F0-only FMISC/FCMP)
    def It1UnitF1 : ProcResource<1>; // F1 (FMAC, XMA)
    def It1UnitB  : ProcResource<3>; // B0, B1, B2 (branches)
  }

  // Strict containment hierarchy: M,I ⊂ A; F0,F1 ⊂ F.
  def It1UnitM : ProcResGroup<[It1UnitM0, It1UnitM1]>;
  def It1UnitI : ProcResGroup<[It1UnitI0, It1UnitI1]>;
  def It1UnitA : ProcResGroup<[It1UnitM0, It1UnitM1, It1UnitI0, It1UnitI1]>;
  def It1UnitF : ProcResGroup<[It1UnitF0, It1UnitF1]>;

  // Integer ALU & compare.
  def : WriteRes<WriteALU,      [It1UnitA]>  { let Latency = 1; }
  def : WriteRes<WriteShlAdd,   [It1UnitA]>  { let Latency = 2; }
  def : WriteRes<WriteMMALU,    [It1UnitA]>  { let Latency = 2; }
  def : WriteRes<WriteCmp,      [It1UnitA]>  { let Latency = 1; }
  def : WriteRes<WriteCmp2,     []>          { let Latency = 1; let NumMicroOps = 0; }

  // Integer I-unit.
  def : WriteRes<WriteCmpI,     [It1UnitI0]> { let Latency = 1; }
  def : WriteRes<WriteShift,    [It1UnitI]>  { let Latency = 1; }
  def : WriteRes<WriteShiftI0,  [It1UnitI0]> { let Latency = 1; }
  def : WriteRes<WritePopcnt,   [It1UnitI0]> { let Latency = 2; }
  def : WriteRes<WriteBitCnt,   [It1UnitI]>  { let Latency = 1; }
  def : WriteRes<WriteShiftVar, [It1UnitI]>  { let Latency = 2; }
  def : WriteRes<WriteMul,      [It1UnitI0]> { let Latency = 2; }
  def : WriteRes<WriteMovToBr,  [It1UnitI0]> { let Latency = 1; }
  def : WriteRes<WriteMovFromBr,[It1UnitI0]> { let Latency = 2; }

  // Memory M-unit.
  def : WriteRes<WriteLoad,       [It1UnitM]>  { let Latency = 2; }
  def : WriteRes<WriteLoadFill,   [It1UnitM]>  { let Latency = 2; }
  def : WriteRes<WriteCheckLoad,  [It1UnitM]>  { let Latency = 0; }
  def : WriteRes<WriteAdr,        []>          { let Latency = 1; let NumMicroOps = 0; }
  def : WriteRes<WriteStore,      [It1UnitM]>  { let Latency = 1; }
  def : WriteRes<WriteAtomic,     [It1UnitM0]> { let Latency = 9; }
  def : WriteRes<WriteFPLoad,     [It1UnitM]>  { let Latency = 9; }
  def : WriteRes<WriteFPLoadPair, [It1UnitM]>  { let Latency = 9; }
  def : WriteRes<WriteFPCheckLoad,[It1UnitM]>  { let Latency = 0; }
  def : WriteRes<WriteFPLoad2,    []>          { let Latency = 9; let NumMicroOps = 0; }
  def : WriteRes<WriteFPStore,    [It1UnitM]>  { let Latency = 1; }
  def : WriteRes<WriteGetf,       [It1UnitM0]> { let Latency = 2; }
  def : WriteRes<WriteSetf,       [It1UnitM]>  { let Latency = 9; }
  def : WriteRes<WriteAlloc,      [It1UnitM0]> { let Latency = 1; let BeginGroup = 1; }

  // Floating-point F-unit (5-cycle FMAC/FMISC, 7-cycle XMA; F0-only FMISC/FCMP).
  def : WriteRes<WriteFMAC,     [It1UnitF]>  { let Latency = 5; }
  def : WriteRes<WriteXMA,      [It1UnitF]>  { let Latency = 7; }
  def : WriteRes<WriteFPMisc,   [It1UnitF0]> { let Latency = 5; }
  def : WriteRes<WriteFPCmp,    [It1UnitF0]> { let Latency = 2; }
  def : WriteRes<WriteFPCmp2,   []>          { let Latency = 2; let NumMicroOps = 0; }
  def : WriteRes<WriteFPRec,    [It1UnitF0]> { let Latency = 5; }

  // Branch, X-unit, system, NOP.
  def : WriteRes<WriteBr,       [It1UnitB]>  { let Latency = 1; let EndGroup = 1; }
  def : WriteRes<WriteMovl,     [It1UnitI]>  { let Latency = 1; let NumMicroOps = 2; }
  def : WriteRes<WriteSys,      [It1UnitM0]> { let Latency = 3; }
  def : WriteRes<WriteSysM2,    [It1UnitM0]> { let Latency = 3; }
  def : WriteRes<WriteSysMLd,   [It1UnitM0]> { let Latency = 2; }
  def : WriteRes<WriteSysMSt,   [It1UnitM]>  { let Latency = 2; }
  def : WriteRes<WriteLFetch,   [It1UnitM]>  { let Latency = 1; }
  def : WriteRes<WriteSysI,     [It1UnitI0]> { let Latency = 2; }
  def : WriteRes<WriteSysF,     [It1UnitF0]> { let Latency = 5; }
  def : WriteRes<WriteSysB,     [It1UnitB]>  { let Latency = 2; }
  def : WriteRes<WriteNop,      []>          { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[WriteALU], (instrs COPY)>;

  // Multi-instruction CodeGen pseudos.
  def : WriteRes<WritePseudoMul,      [It1UnitF]>  { let Latency = 18; let NumMicroOps = 4; }
  def : WriteRes<WritePseudoDiv,      [It1UnitF]>  { let Latency = 48; let NumMicroOps = 12; }
  def : WriteRes<WritePseudoSelect,   [It1UnitA]>  { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoSelectFP, [It1UnitF0]> { let Latency = 5;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoAddr,     [It1UnitM]>  { let Latency = 3;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoSpill,    [It1UnitM]>  { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFill,     [It1UnitM]>  { let Latency = 3;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFSpill,   [It1UnitM]>  { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFFill,    [It1UnitM]>  { let Latency = 10; let NumMicroOps = 2; }

  // Pipeline bypasses & cross-domain stalls.
  def : ReadAdvance<ReadBrPred, 1,
                    [WriteCmp, WriteCmp2, WriteCmpI, WriteFPCmp, WriteFPCmp2]>;
  def : ReadAdvance<ReadBrReg, 1, [WriteMovToBr]>;
  // Merced: ld->MADDR = 3 cyc (+1), MM->MADDR = 4 cyc (+2).
  def : ReadAdvance<ReadMemAddr, -1,
                    [WriteLoad, WriteLoadFill, WriteMMALU, WriteGetf],
                    [0, 0, -1, 0]>;
  def : ReadAdvance<ReadMM, 0>;
}

//===----------------------------------------------------------------------===//
// 2. Intel Itanium 2 (McKinley / Madison, Default) — 6-Wide (4M + 2I + 2F + 3B)
//===----------------------------------------------------------------------===//

def Itanium2Model : SchedMachineModel {
  let IssueWidth = 6;        // 2 bundles (6 syllables) per cycle.
  let MicroOpBufferSize = 0; // Strictly in-order 8-stage EPIC pipeline.
  let LoadLatency = 1;       // 1-cycle prevalidated-tag L1D integer load.
  let HighLatency = 6;       // 6-cycle L2D FP load / setf latency.
  let MispredictPenalty = 6; // 6-cycle branch misprediction penalty.
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

let SchedModel = Itanium2Model in {
  let BufferSize = 0 in {
    def It2UnitM0 : ProcResource<1>; // M0 (int ld, ldfp, chk.a, M0-only mf/srlz/flushrs)
    def It2UnitM1 : ProcResource<1>; // M1 (int ld, ldfp, chk.a)
    def It2UnitM2 : ProcResource<1>; // M2 (st, atomic, setf, M2-only getf/alloc/mov.m/probe/fc/ptc)
    def It2UnitM3 : ProcResource<1>; // M3 (st, atomic, setf, chk.s.m)
    def It2UnitI0 : ProcResource<1>; // I0 (all I ops + I0-only pmpy/mov/popcnt/shrp/extr/dep/tbit/tnat)
    def It2UnitI1 : ProcResource<1>; // I1 (sxt/zxt/czx, var shifts, ALU)
    def It2UnitF  : ProcResource<2>; // F0, F1 (4-cycle symmetric FMAC / XMA / FMISC)
    def It2UnitB  : ProcResource<3>; // B0, B1, B2 (branch units)
  }

  // Strict containment hierarchy: MLd, MSt ⊂ M; M, I ⊂ A.
  def It2UnitMLd : ProcResGroup<[It2UnitM0, It2UnitM1]>;
  def It2UnitMSt : ProcResGroup<[It2UnitM2, It2UnitM3]>;
  def It2UnitM   : ProcResGroup<[It2UnitM0, It2UnitM1, It2UnitM2, It2UnitM3]>;
  def It2UnitI   : ProcResGroup<[It2UnitI0, It2UnitI1]>;
  def It2UnitA   : ProcResGroup<[It2UnitM0, It2UnitM1, It2UnitM2, It2UnitM3,
                                 It2UnitI0, It2UnitI1]>;

  // Integer ALU & compare (fully bypassed 1-cycle ALU, 2-cycle MM ALU).
  def : WriteRes<WriteALU,      [It2UnitA]>  { let Latency = 1; }
  def : WriteRes<WriteShlAdd,   [It2UnitA]>  { let Latency = 1; }
  def : WriteRes<WriteMMALU,    [It2UnitA]>  { let Latency = 2; }
  def : WriteRes<WriteCmp,      [It2UnitA]>  { let Latency = 1; }
  def : WriteRes<WriteCmp2,     []>          { let Latency = 1; let NumMicroOps = 0; }

  // Integer I-unit (Itanium 2 restricts popcnt/shrp/extr/dep/tbit/tnat to I0).
  def : WriteRes<WriteCmpI,     [It2UnitI0]> { let Latency = 1; }
  def : WriteRes<WriteShift,    [It2UnitI]>  { let Latency = 1; }
  def : WriteRes<WriteShiftI0,  [It2UnitI0]> { let Latency = 1; }
  def : WriteRes<WritePopcnt,   [It2UnitI0]> { let Latency = 2; }
  def : WriteRes<WriteBitCnt,   [It2UnitI]>  { let Latency = 1; }
  def : WriteRes<WriteShiftVar, [It2UnitI]>  { let Latency = 2; }
  def : WriteRes<WriteMul,      [It2UnitI0]> { let Latency = 2; }
  def : WriteRes<WriteMovToBr,  [It2UnitI0]> { let Latency = 1; }
  def : WriteRes<WriteMovFromBr,[It2UnitI0]> { let Latency = 2; }

  // Memory M-unit (exact M0/M1 vs M2/M3 and M0-only / M2-only ports).
  def : WriteRes<WriteLoad,       [It2UnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteLoadFill,   [It2UnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteCheckLoad,  [It2UnitMLd]> { let Latency = 0; }
  def : WriteRes<WriteAdr,        []>           { let Latency = 1; let NumMicroOps = 0; }
  def : WriteRes<WriteStore,      [It2UnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteAtomic,     [It2UnitMSt]> { let Latency = 5; }
  def : WriteRes<WriteFPLoad,     [It2UnitM]>   { let Latency = 6; }
  def : WriteRes<WriteFPLoadPair, [It2UnitMLd]> { let Latency = 6; }
  def : WriteRes<WriteFPCheckLoad,[It2UnitMLd]> { let Latency = 0; }
  def : WriteRes<WriteFPLoad2,    []>           { let Latency = 6; let NumMicroOps = 0; }
  def : WriteRes<WriteFPStore,    [It2UnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteGetf,       [It2UnitM2]>  { let Latency = 5; }
  def : WriteRes<WriteSetf,       [It2UnitMSt]> { let Latency = 6; }
  def : WriteRes<WriteAlloc,      [It2UnitM2]>  { let Latency = 2; let BeginGroup = 1; }

  // Floating-point F-unit (fixed 4-cycle FMAC / XMA / FMISC).
  def : WriteRes<WriteFMAC,     [It2UnitF]>  { let Latency = 4; }
  def : WriteRes<WriteXMA,      [It2UnitF]>  { let Latency = 4; }
  def : WriteRes<WriteFPMisc,   [It2UnitF]>  { let Latency = 4; }
  def : WriteRes<WriteFPCmp,    [It2UnitF]>  { let Latency = 2; }
  def : WriteRes<WriteFPCmp2,   []>          { let Latency = 2; let NumMicroOps = 0; }
  def : WriteRes<WriteFPRec,    [It2UnitF]>  { let Latency = 4; }

  // Branch, X-unit, system, NOP.
  def : WriteRes<WriteBr,       [It2UnitB]>   { let Latency = 1; let EndGroup = 1; }
  def : WriteRes<WriteMovl,     [It2UnitI]>   { let Latency = 1; let NumMicroOps = 2; }
  def : WriteRes<WriteSys,      [It2UnitM0]>  { let Latency = 3; }
  def : WriteRes<WriteSysM2,    [It2UnitM2]>  { let Latency = 3; }
  def : WriteRes<WriteSysMLd,   [It2UnitMLd]> { let Latency = 2; }
  def : WriteRes<WriteSysMSt,   [It2UnitMSt]> { let Latency = 2; }
  def : WriteRes<WriteLFetch,   [It2UnitM]>   { let Latency = 1; }
  def : WriteRes<WriteSysI,     [It2UnitI0]>  { let Latency = 2; }
  def : WriteRes<WriteSysF,     [It2UnitF]>   { let Latency = 4; }
  def : WriteRes<WriteSysB,     [It2UnitB]>   { let Latency = 2; }
  def : WriteRes<WriteNop,      []>           { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[WriteALU], (instrs COPY)>;

  // Multi-instruction CodeGen pseudos.
  def : WriteRes<WritePseudoMul,      [It2UnitF]>   { let Latency = 15; let NumMicroOps = 4; }
  def : WriteRes<WritePseudoDiv,      [It2UnitF]>   { let Latency = 36; let NumMicroOps = 12; }
  def : WriteRes<WritePseudoSelect,   [It2UnitA]>   { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoSelectFP, [It2UnitF]>   { let Latency = 4;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoAddr,     [It2UnitMLd]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoSpill,    [It2UnitMSt]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFill,     [It2UnitMLd]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFSpill,   [It2UnitMSt]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFFill,    [It2UnitM]>   { let Latency = 7;  let NumMicroOps = 2; }

  // Pipeline bypasses & cross-domain stalls.
  def : ReadAdvance<ReadBrPred, 1,
                    [WriteCmp, WriteCmp2, WriteCmpI, WriteFPCmp, WriteFPCmp2]>;
  def : ReadAdvance<ReadBrReg, 1, [WriteMovToBr]>;
  // Itanium 2: ld->MADDR = 2 cyc (+1), MM->MADDR = 4 cyc (+2), getf->MADDR = 6 cyc (+1).
  def : ReadAdvance<ReadMemAddr, -1,
                    [WriteLoad, WriteLoadFill, WriteMMALU, WriteGetf],
                    [0, 0, -1, 0]>;
  // getf->MM = 6 cyc (+1).
  def : ReadAdvance<ReadMM, -1, [WriteGetf]>;
}

//===----------------------------------------------------------------------===//
// 3. Intel Itanium 2 9000/9100 (Montecito / Montvale) — 6-Wide Dual-Core EPIC
//    Delta vs. Itanium 2 (Doc 323602-001 Table 2-4 fn. 1):
//      popcnt / shrp / extr / dep / tbit / tnat unlocked to symmetric I0, I1.
//===----------------------------------------------------------------------===//

def MontecitoModel : SchedMachineModel {
  let IssueWidth = 6;        // 2 bundles (6 syllables) per cycle.
  let MicroOpBufferSize = 0; // Strictly in-order 8-stage EPIC pipeline.
  let LoadLatency = 1;       // 1-cycle L1D integer load.
  let HighLatency = 6;       // 6-cycle split L2D FP load latency.
  let MispredictPenalty = 6;
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

let SchedModel = MontecitoModel in {
  let BufferSize = 0 in {
    def MontUnitM0 : ProcResource<1>;
    def MontUnitM1 : ProcResource<1>;
    def MontUnitM2 : ProcResource<1>;
    def MontUnitM3 : ProcResource<1>;
    def MontUnitI0 : ProcResource<1>; // I0 (all I ops + I0-only pmpy/mov br,pr,ip,ar)
    def MontUnitI1 : ProcResource<1>; // I1 (unlocked popcnt/shrp/extr/dep/tbit/tnat)
    def MontUnitF  : ProcResource<2>;
    def MontUnitB  : ProcResource<3>;
  }

  def MontUnitMLd : ProcResGroup<[MontUnitM0, MontUnitM1]>;
  def MontUnitMSt : ProcResGroup<[MontUnitM2, MontUnitM3]>;
  def MontUnitM   : ProcResGroup<[MontUnitM0, MontUnitM1, MontUnitM2, MontUnitM3]>;
  def MontUnitI   : ProcResGroup<[MontUnitI0, MontUnitI1]>;
  def MontUnitA   : ProcResGroup<[MontUnitM0, MontUnitM1, MontUnitM2, MontUnitM3,
                                  MontUnitI0, MontUnitI1]>;

  def : WriteRes<WriteALU,      [MontUnitA]>  { let Latency = 1; }
  def : WriteRes<WriteShlAdd,   [MontUnitA]>  { let Latency = 1; }
  def : WriteRes<WriteMMALU,    [MontUnitA]>  { let Latency = 2; }
  def : WriteRes<WriteCmp,      [MontUnitA]>  { let Latency = 1; }
  def : WriteRes<WriteCmp2,     []>           { let Latency = 1; let NumMicroOps = 0; }

  // Montecito unlocks popcnt/shrp/extr/dep/tbit/tnat to I0/I1.
  def : WriteRes<WriteCmpI,     [MontUnitI]>  { let Latency = 1; }
  def : WriteRes<WriteShift,    [MontUnitI]>  { let Latency = 1; }
  def : WriteRes<WriteShiftI0,  [MontUnitI]>  { let Latency = 1; }
  def : WriteRes<WritePopcnt,   [MontUnitI]>  { let Latency = 2; }
  def : WriteRes<WriteBitCnt,   [MontUnitI]>  { let Latency = 1; }
  def : WriteRes<WriteShiftVar, [MontUnitI]>  { let Latency = 2; }
  def : WriteRes<WriteMul,      [MontUnitI0]> { let Latency = 2; }
  def : WriteRes<WriteMovToBr,  [MontUnitI0]> { let Latency = 1; }
  def : WriteRes<WriteMovFromBr,[MontUnitI0]> { let Latency = 2; }

  def : WriteRes<WriteLoad,       [MontUnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteLoadFill,   [MontUnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteCheckLoad,  [MontUnitMLd]> { let Latency = 0; }
  def : WriteRes<WriteAdr,        []>            { let Latency = 1; let NumMicroOps = 0; }
  def : WriteRes<WriteStore,      [MontUnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteAtomic,     [MontUnitMSt]> { let Latency = 5; }
  def : WriteRes<WriteFPLoad,     [MontUnitM]>   { let Latency = 6; }
  def : WriteRes<WriteFPLoadPair, [MontUnitMLd]> { let Latency = 6; }
  def : WriteRes<WriteFPCheckLoad,[MontUnitMLd]> { let Latency = 0; }
  def : WriteRes<WriteFPLoad2,    []>            { let Latency = 6; let NumMicroOps = 0; }
  def : WriteRes<WriteFPStore,    [MontUnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteGetf,       [MontUnitM2]>  { let Latency = 5; }
  def : WriteRes<WriteSetf,       [MontUnitMSt]> { let Latency = 6; }
  def : WriteRes<WriteAlloc,      [MontUnitM2]>  { let Latency = 2; let BeginGroup = 1; }

  def : WriteRes<WriteFMAC,     [MontUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteXMA,      [MontUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteFPMisc,   [MontUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteFPCmp,    [MontUnitF]>   { let Latency = 2; }
  def : WriteRes<WriteFPCmp2,   []>            { let Latency = 2; let NumMicroOps = 0; }
  def : WriteRes<WriteFPRec,    [MontUnitF]>   { let Latency = 4; }

  def : WriteRes<WriteBr,       [MontUnitB]>   { let Latency = 1; let EndGroup = 1; }
  def : WriteRes<WriteMovl,     [MontUnitI]>   { let Latency = 1; let NumMicroOps = 2; }
  def : WriteRes<WriteSys,      [MontUnitM0]>  { let Latency = 3; }
  def : WriteRes<WriteSysM2,    [MontUnitM2]>  { let Latency = 3; }
  def : WriteRes<WriteSysMLd,   [MontUnitMLd]> { let Latency = 2; }
  def : WriteRes<WriteSysMSt,   [MontUnitMSt]> { let Latency = 2; }
  def : WriteRes<WriteLFetch,   [MontUnitM]>   { let Latency = 1; }
  def : WriteRes<WriteSysI,     [MontUnitI0]>  { let Latency = 2; }
  def : WriteRes<WriteSysF,     [MontUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteSysB,     [MontUnitB]>   { let Latency = 2; }
  def : WriteRes<WriteNop,      []>            { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[WriteALU], (instrs COPY)>;

  def : WriteRes<WritePseudoMul,      [MontUnitF]>   { let Latency = 15; let NumMicroOps = 4; }
  def : WriteRes<WritePseudoDiv,      [MontUnitF]>   { let Latency = 36; let NumMicroOps = 12; }
  def : WriteRes<WritePseudoSelect,   [MontUnitA]>   { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoSelectFP, [MontUnitF]>   { let Latency = 4;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoAddr,     [MontUnitMLd]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoSpill,    [MontUnitMSt]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFill,     [MontUnitMLd]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFSpill,   [MontUnitMSt]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFFill,    [MontUnitM]>   { let Latency = 7;  let NumMicroOps = 2; }

  def : ReadAdvance<ReadBrPred, 1,
                    [WriteCmp, WriteCmp2, WriteCmpI, WriteFPCmp, WriteFPCmp2]>;
  def : ReadAdvance<ReadBrReg, 1, [WriteMovToBr]>;
  def : ReadAdvance<ReadMemAddr, -1,
                    [WriteLoad, WriteLoadFill, WriteMMALU, WriteGetf],
                    [0, 0, -1, 0]>;
  def : ReadAdvance<ReadMM, -1, [WriteGetf]>;
}

//===----------------------------------------------------------------------===//
// 4. Intel Itanium 9300 (Tukwila) — 6-Wide Quad-Core EPIC
//    Verified latencies (Doc 323602-001 Table 2-6):
//      L2D FP load = 6 cyc, setf = 6 cyc, HighLatency = 6.
//===----------------------------------------------------------------------===//

def TukwilaModel : SchedMachineModel {
  let IssueWidth = 6;        // 2 bundles (6 syllables) per cycle.
  let MicroOpBufferSize = 0; // Strictly in-order 8-stage EPIC pipeline.
  let LoadLatency = 1;       // 1-cycle L1D integer load.
  let HighLatency = 6;       // 6-cycle split 256 KB L2D FP load / setf latency.
  let MispredictPenalty = 6;
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

let SchedModel = TukwilaModel in {
  let BufferSize = 0 in {
    def TukUnitM0 : ProcResource<1>;
    def TukUnitM1 : ProcResource<1>;
    def TukUnitM2 : ProcResource<1>;
    def TukUnitM3 : ProcResource<1>;
    def TukUnitI0 : ProcResource<1>;
    def TukUnitI1 : ProcResource<1>;
    def TukUnitF  : ProcResource<2>;
    def TukUnitB  : ProcResource<3>;
  }

  def TukUnitMLd : ProcResGroup<[TukUnitM0, TukUnitM1]>;
  def TukUnitMSt : ProcResGroup<[TukUnitM2, TukUnitM3]>;
  def TukUnitM   : ProcResGroup<[TukUnitM0, TukUnitM1, TukUnitM2, TukUnitM3]>;
  def TukUnitI   : ProcResGroup<[TukUnitI0, TukUnitI1]>;
  def TukUnitA   : ProcResGroup<[TukUnitM0, TukUnitM1, TukUnitM2, TukUnitM3,
                                 TukUnitI0, TukUnitI1]>;

  def : WriteRes<WriteALU,      [TukUnitA]>  { let Latency = 1; }
  def : WriteRes<WriteShlAdd,   [TukUnitA]>  { let Latency = 1; }
  def : WriteRes<WriteMMALU,    [TukUnitA]>  { let Latency = 2; }
  def : WriteRes<WriteCmp,      [TukUnitA]>  { let Latency = 1; }
  def : WriteRes<WriteCmp2,     []>          { let Latency = 1; let NumMicroOps = 0; }

  def : WriteRes<WriteCmpI,     [TukUnitI]>  { let Latency = 1; }
  def : WriteRes<WriteShift,    [TukUnitI]>  { let Latency = 1; }
  def : WriteRes<WriteShiftI0,  [TukUnitI]>  { let Latency = 1; }
  def : WriteRes<WritePopcnt,   [TukUnitI]>  { let Latency = 2; }
  def : WriteRes<WriteBitCnt,   [TukUnitI]>  { let Latency = 1; }
  def : WriteRes<WriteShiftVar, [TukUnitI]>  { let Latency = 2; }
  def : WriteRes<WriteMul,      [TukUnitI0]> { let Latency = 2; }
  def : WriteRes<WriteMovToBr,  [TukUnitI0]> { let Latency = 1; }
  def : WriteRes<WriteMovFromBr,[TukUnitI0]> { let Latency = 2; }

  def : WriteRes<WriteLoad,       [TukUnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteLoadFill,   [TukUnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteCheckLoad,  [TukUnitMLd]> { let Latency = 0; }
  def : WriteRes<WriteAdr,        []>           { let Latency = 1; let NumMicroOps = 0; }
  def : WriteRes<WriteStore,      [TukUnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteAtomic,     [TukUnitMSt]> { let Latency = 5; }
  def : WriteRes<WriteFPLoad,     [TukUnitM]>   { let Latency = 6; }
  def : WriteRes<WriteFPLoadPair, [TukUnitMLd]> { let Latency = 6; }
  def : WriteRes<WriteFPCheckLoad,[TukUnitMLd]> { let Latency = 0; }
  def : WriteRes<WriteFPLoad2,    []>           { let Latency = 6; let NumMicroOps = 0; }
  def : WriteRes<WriteFPStore,    [TukUnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteGetf,       [TukUnitM2]>  { let Latency = 5; }
  def : WriteRes<WriteSetf,       [TukUnitMSt]> { let Latency = 6; }
  def : WriteRes<WriteAlloc,      [TukUnitM2]>  { let Latency = 2; let BeginGroup = 1; }

  def : WriteRes<WriteFMAC,     [TukUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteXMA,      [TukUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteFPMisc,   [TukUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteFPCmp,    [TukUnitF]>   { let Latency = 2; }
  def : WriteRes<WriteFPCmp2,   []>           { let Latency = 2; let NumMicroOps = 0; }
  def : WriteRes<WriteFPRec,    [TukUnitF]>   { let Latency = 4; }

  def : WriteRes<WriteBr,       [TukUnitB]>   { let Latency = 1; let EndGroup = 1; }
  def : WriteRes<WriteMovl,     [TukUnitI]>   { let Latency = 1; let NumMicroOps = 2; }
  def : WriteRes<WriteSys,      [TukUnitM0]>  { let Latency = 3; }
  def : WriteRes<WriteSysM2,    [TukUnitM2]>  { let Latency = 3; }
  def : WriteRes<WriteSysMLd,   [TukUnitMLd]> { let Latency = 2; }
  def : WriteRes<WriteSysMSt,   [TukUnitMSt]> { let Latency = 2; }
  def : WriteRes<WriteLFetch,   [TukUnitM]>   { let Latency = 1; }
  def : WriteRes<WriteSysI,     [TukUnitI0]>  { let Latency = 2; }
  def : WriteRes<WriteSysF,     [TukUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteSysB,     [TukUnitB]>   { let Latency = 2; }
  def : WriteRes<WriteNop,      []>           { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[WriteALU], (instrs COPY)>;

  def : WriteRes<WritePseudoMul,      [TukUnitF]>   { let Latency = 15; let NumMicroOps = 4; }
  def : WriteRes<WritePseudoDiv,      [TukUnitF]>   { let Latency = 36; let NumMicroOps = 12; }
  def : WriteRes<WritePseudoSelect,   [TukUnitA]>   { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoSelectFP, [TukUnitF]>   { let Latency = 4;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoAddr,     [TukUnitMLd]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoSpill,    [TukUnitMSt]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFill,     [TukUnitMLd]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFSpill,   [TukUnitMSt]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFFill,    [TukUnitM]>   { let Latency = 7;  let NumMicroOps = 2; }

  def : ReadAdvance<ReadBrPred, 1,
                    [WriteCmp, WriteCmp2, WriteCmpI, WriteFPCmp, WriteFPCmp2]>;
  def : ReadAdvance<ReadBrReg, 1, [WriteMovToBr]>;
  def : ReadAdvance<ReadMemAddr, -1,
                    [WriteLoad, WriteLoadFill, WriteMMALU, WriteGetf],
                    [0, 0, -1, 0]>;
  def : ReadAdvance<ReadMM, -1, [WriteGetf]>;
}

//===----------------------------------------------------------------------===//
// 5. Intel Itanium 9500 (Poulson / Kittson) — 12-Wide (4 Bundles/Cycle) EPIC
//    Backend pipelines (Doc 327132-001 Table 2-2, Table 2-20):
//      2M (M0, M1 unified) + 2I (I0, I1) + 2A (A0, A1) + 2F + 3B + 1N
//      11-stage (4 FE + 7 BE), MispredictPenalty = 10 cycles (bruFlushWrb).
//===----------------------------------------------------------------------===//

def PoulsonModel : SchedMachineModel {
  let IssueWidth = 12;        // 4 bundles (12 syllables) issue & retire per cycle.
  let MicroOpBufferSize = 0;  // Strictly in-order 11-stage (4 FE + 7 BE) EPIC.
  let LoadLatency = 1;        // 1-cycle FLD integer load (Table 2-12, 2-25).
  let HighLatency = 9;        // 9-cycle MLD FP load / setf latency (Table 2-13, 2-26).
  let MispredictPenalty = 10; // 10-cycle bruFlushWrb penalty (Table 2-20).
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

let SchedModel = PoulsonModel in {
  let BufferSize = 0 in {
    def PoulsonUnitM0 : ProcResource<1>; // M0 (unified ld/st + M0-only alloc/mf/srlz/sys)
    def PoulsonUnitM1 : ProcResource<1>; // M1 (unified ld/st/setf/getf/atomic/ALU)
    def PoulsonUnitI0 : ProcResource<1>; // I0 (ALU, MM, shift, misc I, I0-only IMUL/mov-from)
    def PoulsonUnitI1 : ProcResource<1>; // I1 (ALU, MM, shift, misc I)
    def PoulsonUnitA0 : ProcResource<1>; // A0 (1-cycle ALU, 2-cycle MM ALU)
    def PoulsonUnitA1 : ProcResource<1>; // A1 (1-cycle ALU, 2-cycle MM ALU)
    def PoulsonUnitF  : ProcResource<2>; // F0, F1 (6-cycle FMAC & FMISC)
    def PoulsonUnitB  : ProcResource<3>; // B0, B1, B2 (branch units)
  }

  // Strict containment hierarchy for TableGen verifyProcResourceGroups:
  // M ⊂ ALU; I, A ⊂ MMALU ⊂ ALU.
  def PoulsonUnitM     : ProcResGroup<[PoulsonUnitM0, PoulsonUnitM1]>;
  def PoulsonUnitI     : ProcResGroup<[PoulsonUnitI0, PoulsonUnitI1]>;
  def PoulsonUnitA     : ProcResGroup<[PoulsonUnitA0, PoulsonUnitA1]>;
  def PoulsonUnitMMALU : ProcResGroup<[PoulsonUnitI0, PoulsonUnitI1,
                                       PoulsonUnitA0, PoulsonUnitA1]>;
  def PoulsonUnitALU   : ProcResGroup<[PoulsonUnitM0, PoulsonUnitM1,
                                       PoulsonUnitI0, PoulsonUnitI1,
                                       PoulsonUnitA0, PoulsonUnitA1]>;

  // Integer ALU & compare (Table 2-3 & Table 2-12: 6 ALU ports; A9/A10 on I+A).
  def : WriteRes<WriteALU,      [PoulsonUnitALU]>   { let Latency = 1; }
  def : WriteRes<WriteShlAdd,   [PoulsonUnitALU]>   { let Latency = 1; }
  def : WriteRes<WriteMMALU,    [PoulsonUnitMMALU]> { let Latency = 2; }
  def : WriteRes<WriteCmp,      [PoulsonUnitALU]>   { let Latency = 1; }
  def : WriteRes<WriteCmp2,     []>                 { let Latency = 1; let NumMicroOps = 0; }

  // Integer I-unit (Table 2-4 & Table 2-12: IMUL is I0-only 4 cyc; BITCNT/czx = 2 cyc).
  def : WriteRes<WriteCmpI,     [PoulsonUnitI]>     { let Latency = 1; }
  def : WriteRes<WriteShift,    [PoulsonUnitI]>     { let Latency = 1; }
  def : WriteRes<WriteShiftI0,  [PoulsonUnitI]>     { let Latency = 1; }
  def : WriteRes<WritePopcnt,   [PoulsonUnitI]>     { let Latency = 2; }
  def : WriteRes<WriteBitCnt,   [PoulsonUnitI]>     { let Latency = 2; }
  def : WriteRes<WriteShiftVar, [PoulsonUnitI]>     { let Latency = 2; }
  def : WriteRes<WriteMul,      [PoulsonUnitI0]>    { let Latency = 4; }
  def : WriteRes<WriteMovToBr,  [PoulsonUnitI]>     { let Latency = 1; }
  def : WriteRes<WriteMovFromBr,[PoulsonUnitI0]>    { let Latency = 2; }

  // Memory M-unit (Tables 2-5, 2-12, 2-13, 2-25, 2-26: unified M0/M1; M0-only alloc/sys).
  def : WriteRes<WriteLoad,       [PoulsonUnitM]>   { let Latency = 1; }
  def : WriteRes<WriteLoadFill,   [PoulsonUnitM]>   { let Latency = 2; }
  def : WriteRes<WriteCheckLoad,  [PoulsonUnitM]>   { let Latency = 0; }
  def : WriteRes<WriteAdr,        []>               { let Latency = 1; let NumMicroOps = 0; }
  def : WriteRes<WriteStore,      [PoulsonUnitM]>   { let Latency = 1; }
  def : WriteRes<WriteAtomic,     [PoulsonUnitM]>   { let Latency = 8; }
  def : WriteRes<WriteFPLoad,     [PoulsonUnitM]>   { let Latency = 9; }
  def : WriteRes<WriteFPLoadPair, [PoulsonUnitM]>   { let Latency = 9; }
  def : WriteRes<WriteFPCheckLoad,[PoulsonUnitM]>   { let Latency = 0; }
  def : WriteRes<WriteFPLoad2,    []>               { let Latency = 9; let NumMicroOps = 0; }
  def : WriteRes<WriteFPStore,    [PoulsonUnitM]>   { let Latency = 1; }
  def : WriteRes<WriteGetf,       [PoulsonUnitM]>   { let Latency = 8; }
  def : WriteRes<WriteSetf,       [PoulsonUnitM]>   { let Latency = 9; }
  def : WriteRes<WriteAlloc,      [PoulsonUnitM0]>  { let Latency = 2; let BeginGroup = 1; }

  // Floating-point F-unit (Table 2-6, Table 2-13, Table 2-14: 6-cycle FMAC/FMISC).
  def : WriteRes<WriteFMAC,     [PoulsonUnitF]>     { let Latency = 6; }
  def : WriteRes<WriteXMA,      [PoulsonUnitF]>     { let Latency = 6; }
  def : WriteRes<WriteFPMisc,   [PoulsonUnitF]>     { let Latency = 6; }
  def : WriteRes<WriteFPCmp,    [PoulsonUnitF]>     { let Latency = 3; }
  def : WriteRes<WriteFPCmp2,   []>                 { let Latency = 3; let NumMicroOps = 0; }
  def : WriteRes<WriteFPRec,    [PoulsonUnitF]>     { let Latency = 6; }

  // Branch, X-unit, system, squashed N-port NOP.
  def : WriteRes<WriteBr,       [PoulsonUnitB]>     { let Latency = 1; let EndGroup = 1; }
  def : WriteRes<WriteMovl,     [PoulsonUnitI]>     { let Latency = 1; let NumMicroOps = 2; }
  def : WriteRes<WriteSys,      [PoulsonUnitM0]>    { let Latency = 3; }
  def : WriteRes<WriteSysM2,    [PoulsonUnitM0]>    { let Latency = 3; }
  def : WriteRes<WriteSysMLd,   [PoulsonUnitM]>     { let Latency = 2; }
  def : WriteRes<WriteSysMSt,   [PoulsonUnitM]>     { let Latency = 2; }
  def : WriteRes<WriteLFetch,   [PoulsonUnitM]>     { let Latency = 1; }
  def : WriteRes<WriteSysI,     [PoulsonUnitI0]>    { let Latency = 2; }
  def : WriteRes<WriteSysF,     [PoulsonUnitF]>     { let Latency = 6; }
  def : WriteRes<WriteSysB,     [PoulsonUnitB]>     { let Latency = 2; }
  def : WriteRes<WriteNop,      []>                 { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[WriteALU], (instrs COPY)>;

  // Multi-instruction CodeGen pseudos.
  def : WriteRes<WritePseudoMul,      [PoulsonUnitF]>   { let Latency = 23; let NumMicroOps = 4; }
  def : WriteRes<WritePseudoDiv,      [PoulsonUnitF]>   { let Latency = 52; let NumMicroOps = 12; }
  def : WriteRes<WritePseudoSelect,   [PoulsonUnitALU]> { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoSelectFP, [PoulsonUnitF]>   { let Latency = 6;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoAddr,     [PoulsonUnitM]>   { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoSpill,    [PoulsonUnitM]>   { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFill,     [PoulsonUnitM]>   { let Latency = 3;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFSpill,   [PoulsonUnitM]>   { let Latency = 2;  let NumMicroOps = 2; }
  def : WriteRes<WritePseudoFFill,    [PoulsonUnitM]>   { let Latency = 10; let NumMicroOps = 2; }

  // Pipeline bypasses & cross-domain stalls (Table 2-12, 2-14, 2-25):
  //   cmp/tbit->br = 0 cyc, mov b->br = 0 cyc, fcmp->br = 2 cyc (3 - 1).
  //   ld/ISHFT/MM/IMULT/getf -> MADDR = +1 cyc.
  def : ReadAdvance<ReadBrPred, 1,
                    [WriteCmp, WriteCmp2, WriteCmpI, WriteFPCmp, WriteFPCmp2]>;
  def : ReadAdvance<ReadBrReg, 1, [WriteMovToBr]>;
  def : ReadAdvance<ReadMemAddr, -1,
                    [WriteLoad, WriteLoadFill, WriteShift, WriteShiftI0,
                     WriteShiftVar, WriteMMALU, WriteMul, WriteGetf]>;
  def : ReadAdvance<ReadMM, 0>;
}
