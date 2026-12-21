//===-- IA64Schedule.td - IA-64 Scheduling Models ----------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Modern LLVM MCSchedModel descriptions for the Intel Itanium (IA-64)
// in-order EPIC processor family:
//   - Itanium 1 (Merced):             6-wide (2 bundles/cycle), 2M+2I+2F+3B
//   - Itanium 2 (McKinley / Madison): 6-wide (2 bundles/cycle), 4M+2I+2F+3B
//   - Itanium 2 9000/9100 (Montecito):6-wide (2 bundles/cycle), 4M+2I+2F+3B
//   - Itanium 9300 (Tukwila):         6-wide (2 bundles/cycle), 4M+2I+2F+3B
//   - Itanium 9500 (Poulson / Kittson): 12-wide (4 bundles/cycle),
//                                     2M+2I+2A+2F+3B+1N (6 ALU ports)
//
// Derived from Intel Itanium Processor 9500 Series Reference Manual
// (327132-001), Intel Itanium 2 Processor Reference Manual for Software
// Development and Optimization (251110), and McNairy & Soltis (IEEE Micro).
//
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// 11-Unit Functional Units & Itinerary Classes (for MachinePipeliner DFA)
//===----------------------------------------------------------------------===//

def FU_M0 : FuncUnit;
def FU_M1 : FuncUnit;
def FU_M2 : FuncUnit;
def FU_M3 : FuncUnit;
def FU_I0 : FuncUnit;
def FU_I1 : FuncUnit;
def FU_F0 : FuncUnit;
def FU_F1 : FuncUnit;
def FU_B0 : FuncUnit;
def FU_B1 : FuncUnit;
def FU_B2 : FuncUnit;

def IIC_ALU   : InstrItinClass;
def IIC_M     : InstrItinClass;
def IIC_MLd   : InstrItinClass;
def IIC_MSt   : InstrItinClass;
def IIC_I     : InstrItinClass;
def IIC_I0    : InstrItinClass;
def IIC_F     : InstrItinClass;
def IIC_B     : InstrItinClass;
def IIC_Nop   : InstrItinClass;

def IA64Itineraries : ProcessorItineraries<
    [FU_M0, FU_M1, FU_M2, FU_M3, FU_I0, FU_I1, FU_F0, FU_F1, FU_B0, FU_B1, FU_B2],
    [], [
  InstrItinData<IIC_ALU, [InstrStage<1, [FU_M0, FU_M1, FU_M2, FU_M3, FU_I0, FU_I1]>]>,
  InstrItinData<IIC_M,   [InstrStage<1, [FU_M0, FU_M1, FU_M2, FU_M3]>]>,
  InstrItinData<IIC_MLd, [InstrStage<1, [FU_M0, FU_M1]>]>,
  InstrItinData<IIC_MSt, [InstrStage<1, [FU_M2, FU_M3]>]>,
  InstrItinData<IIC_I,   [InstrStage<1, [FU_I0, FU_I1]>]>,
  InstrItinData<IIC_I0,  [InstrStage<1, [FU_I0]>]>,
  InstrItinData<IIC_F,   [InstrStage<1, [FU_F0, FU_F1]>]>,
  InstrItinData<IIC_B,   [InstrStage<1, [FU_B0, FU_B1, FU_B2]>]>,
  InstrItinData<IIC_Nop, []>
]>;

//===----------------------------------------------------------------------===//
// Target-Wide SchedWrite Definitions
//===----------------------------------------------------------------------===//

// Integer ALU & compare writes (A-unit: executes on M or I, or A on Poulson).
def WriteALU      : SchedWrite; // A1/A3/A4/A5: add, sub, and, or, xor, adds, addl
def WriteShlAdd   : SchedWrite; // A2: shladd, shladdp4
def WriteMMALU    : SchedWrite; // A9: padd, psub, pavg, pcmp (I/A-only on Poulson)
def WriteCmp      : SchedWrite; // A6-A8: cmp, cmp4 (primary predicate def)
def WriteCmp2     : SchedWrite; // Secondary predicate def (0 uops, 0 resources)

// Integer I-unit writes.
def WriteCmpI     : SchedWrite; // I16/I17/I30: tbit, tnat, tf (primary def)
def WriteShift    : SchedWrite; // I10-I15 (shrp/extr/dep), I29 (sxt/zxt)
def WriteShiftVar : SchedWrite; // I5/I7 (shl/shr/shr.u), I9 (popcnt/clz), I29 (czx)
def WriteMMI      : SchedWrite; // I2-I8: unpack, mix, pack, pmin, pmax, mux, pshl/pshr
def WriteMul      : SchedWrite; // I1/I2: pmpy2, pmpyshr2 (I0-only on Itanium 2/9300/9500)
def WriteMovToBr  : SchedWrite; // I21: mov b1 = r2
def WriteMovFromBr: SchedWrite; // I22: mov r1 = b2

// Consumer-side operand read classes (Table 2-6 of Intel Itanium 9300 SDM):
// Multimedia consumers observe 3-cycle bypass from ALU/Shift/Load (N+2 on L1D),
// 2-cycle bypass from Multimedia producers, and 6-cycle bypass from getf.
def ReadMM        : SchedRead;

// Memory M-unit writes.
def WriteLoad     : SchedWrite; // M1-M3: integer L1D loads (ld1/2/4/8, ld16)
def WriteLoadFill : SchedWrite; // M1-M3: ld8.fill (2 cyc on Poulson)
def WriteAdr      : SchedWrite; // Post-increment base writeback (0 uops, 0 res)
def WriteStore    : SchedWrite; // M4-M5: integer stores (st1/2/4/8, st8.spill, st16)
def WriteAtomic   : SchedWrite; // M16-M17: cmpxchg, xchg, fetchadd, cmp8xchg16
def WriteFPLoad     : SchedWrite; // M6-M8: scalar FP loads (bypass L1D -> L2D/MLD)
def WriteFPLoadPair : SchedWrite; // M11-M12: paired FP loads (M0/M1 on Itanium 2+)
def WriteFPLoad2    : SchedWrite; // Secondary FP def of ldfp* pair (0 uops, 0 res)
def WriteFPStore  : SchedWrite; // M9-M10: FP stores (stfs/stfd/stfe/stf8/stf.spill)
def WriteGetf     : SchedWrite; // M19: getf.{sig,exp,s,d}
def WriteSetf     : SchedWrite; // M18: setf.{sig,exp,s,d}
def WriteAlloc    : SchedWrite; // M34: alloc (must begin instruction group)

// Floating-point F-unit writes.
def WriteFMAC     : SchedWrite; // F1 (fma/fms/fnma), F10 (fcvt)
def WriteXMA      : SchedWrite; // F2: xma.{l,h,hu}
def WriteFPMisc   : SchedWrite; // F3 (fselect), F8 (fmin/fmax), F9 (fmerge/flog)
def WriteFPCmp    : SchedWrite; // F4 (fcmp), F5 (fclass) (primary predicate def)
def WriteFPCmp2   : SchedWrite; // Secondary FP predicate def (0 uops, 0 res)
def WriteFPRec    : SchedWrite; // F6 (frcpa), F7 (frsqrta) (primary FR def)
def WriteDivRem2  : SchedWrite; // Secondary integer div/rem result (0 uops)

// Branch, extended-slot, system, and NOP writes.
def WriteBr       : SchedWrite; // B1-B5, X3-X4: branches, calls, returns
def WriteMovl     : SchedWrite; // X2: movl (occupies L+X slots in MLX bundle)
def WriteSys      : SchedWrite; // M-unit system/serialization/AR/CR/PSR/chk/lfetch
def WriteSysI     : SchedWrite; // I-unit system/AR/PR/IP/chk.s.i/break.i
def WriteSysF     : SchedWrite; // F-unit status/check/break (fsetc/fclrf/fchkf)
def WriteSysB     : SchedWrite; // B-unit system ops (cover/clrrrb/rfi/bsw/epc)
def WriteNop      : SchedWrite; // nop.{m,i,f,b,x}, hint.*, brp.*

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
    def It1UnitM : ProcResource<2>; // M0, M1 (loads, stores, int ALU)
    def It1UnitI : ProcResource<2>; // I0, I1 (shifts, misc I, int ALU)
    def It1UnitF : ProcResource<2>; // F0, F1 (5-cycle FMAC / XMA)
    def It1UnitB : ProcResource<3>; // B0, B1, B2 (branches)
  }

  // Keep ProcResGroup unreserved (default BufferSize = -1) so leaf resources
  // enforce per-port hazards without collapsing the M+I cluster to 1-wide.
  def It1UnitA : ProcResGroup<[It1UnitM, It1UnitI]>;

  // Integer ALU & compare.
  def : WriteRes<WriteALU,      [It1UnitA]> { let Latency = 1; }
  def : WriteRes<WriteShlAdd,   [It1UnitA]> { let Latency = 2; }
  def : WriteRes<WriteMMALU,    [It1UnitA]> { let Latency = 2; }
  def : WriteRes<WriteCmp,      [It1UnitA]> { let Latency = 1; }
  def : WriteRes<WriteCmp2,     []>         { let Latency = 1; let NumMicroOps = 0; }

  // Integer I-unit.
  def : WriteRes<WriteCmpI,     [It1UnitI]> { let Latency = 1; }
  def : WriteRes<WriteShift,    [It1UnitI]> { let Latency = 1; }
  def : WriteRes<WriteShiftVar, [It1UnitI]> { let Latency = 2; }
  def : WriteRes<WriteMMI,      [It1UnitI]> { let Latency = 2; }
  def : WriteRes<WriteMul,      [It1UnitI]> { let Latency = 2; }
  def : ReadAdvance<ReadMM, 0>;
  def : WriteRes<WriteMovToBr,  [It1UnitI]> { let Latency = 1; }
  def : WriteRes<WriteMovFromBr,[It1UnitI]> { let Latency = 2; }

  // Memory M-unit.
  def : WriteRes<WriteLoad,     [It1UnitM]> { let Latency = 2; }
  def : WriteRes<WriteLoadFill, [It1UnitM]> { let Latency = 2; }
  def : WriteRes<WriteAdr,      []>         { let Latency = 1; let NumMicroOps = 0; }
  def : WriteRes<WriteStore,    [It1UnitM]> { let Latency = 1; }
  def : WriteRes<WriteAtomic,   [It1UnitM]> { let Latency = 9; }
  def : WriteRes<WriteFPLoad,     [It1UnitM]> { let Latency = 9; }
  def : WriteRes<WriteFPLoadPair, [It1UnitM]> { let Latency = 9; }
  def : WriteRes<WriteFPLoad2,    []>         { let Latency = 9; let NumMicroOps = 0; }
  def : WriteRes<WriteFPStore,  [It1UnitM]> { let Latency = 1; }
  def : WriteRes<WriteGetf,     [It1UnitM]> { let Latency = 2; }
  def : WriteRes<WriteSetf,     [It1UnitM]> { let Latency = 9; }
  def : WriteRes<WriteAlloc,    [It1UnitM]> { let Latency = 1; let BeginGroup = 1; }

  // Floating-point F-unit (5-cycle FMAC/XMA on Merced).
  def : WriteRes<WriteFMAC,     [It1UnitF]> { let Latency = 5; }
  def : WriteRes<WriteXMA,      [It1UnitF]> { let Latency = 5; }
  def : WriteRes<WriteFPMisc,   [It1UnitF]> { let Latency = 5; }
  def : WriteRes<WriteFPCmp,    [It1UnitF]> { let Latency = 2; }
  def : WriteRes<WriteFPCmp2,   []>         { let Latency = 2; let NumMicroOps = 0; }
  def : WriteRes<WriteFPRec,    [It1UnitF]> { let Latency = 5; }
  def : WriteRes<WriteDivRem2,  []> { let Latency = 5; let NumMicroOps = 0; }

  // Branch, X-unit, system, NOP.
  def : WriteRes<WriteBr,       [It1UnitB]> { let Latency = 1; let EndGroup = 1; }
  def : WriteRes<WriteMovl,     [It1UnitI]> { let Latency = 1; let NumMicroOps = 2; }
  def : WriteRes<WriteSys,      [It1UnitM]> { let Latency = 3; }
  def : WriteRes<WriteSysI,     [It1UnitI]> { let Latency = 2; }
  def : WriteRes<WriteSysF,     [It1UnitF]> { let Latency = 5; }
  def : WriteRes<WriteSysB,     [It1UnitB]> { let Latency = 2; }
  def : WriteRes<WriteNop,      []>         { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[WriteALU], (instrs COPY)>;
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
  let Itineraries = IA64Itineraries;
}

let SchedModel = Itanium2Model in {
  let BufferSize = 0 in {
    def It2UnitMLd : ProcResource<2>; // M0, M1: integer loads, FP loads, ALU
    def It2UnitMSt : ProcResource<2>; // M2, M3: stores, FP loads, getf/setf, ALU
    def It2UnitI0  : ProcResource<1>; // I0: pmpy2/pmpyshr2, mux, shifts, MM, ALU
    def It2UnitI1  : ProcResource<1>; // I1: shifts, MM, ALU
    def It2UnitF   : ProcResource<2>; // F0, F1: 4-cycle FMAC / XMA
    def It2UnitB   : ProcResource<3>; // B0, B1, B2: branch units
  }

  // Strict containment hierarchy: It2UnitI ⊂ It2UnitA, It2UnitM ⊂ It2UnitA.
  def It2UnitI   : ProcResGroup<[It2UnitI0, It2UnitI1]>;
  def It2UnitM   : ProcResGroup<[It2UnitMLd, It2UnitMSt]>;
  def It2UnitA   : ProcResGroup<[It2UnitMLd, It2UnitMSt, It2UnitI0, It2UnitI1]>;

  // Integer ALU & compare (fully bypassed 1-cycle ALU; MM->ALU=3, MM->MM=2).
  def : WriteRes<WriteALU,      [It2UnitA]>   { let Latency = 1; }
  def : WriteRes<WriteShlAdd,   [It2UnitA]>   { let Latency = 1; }
  def : WriteRes<WriteMMALU,    [It2UnitA]>   { let Latency = 3; }
  def : WriteRes<WriteCmp,      [It2UnitA]>   { let Latency = 1; }
  def : WriteRes<WriteCmp2,     []>           { let Latency = 1; let NumMicroOps = 0; }

  // Integer I-unit.
  def : WriteRes<WriteCmpI,     [It2UnitI]>   { let Latency = 1; }
  def : WriteRes<WriteShift,    [It2UnitI]>   { let Latency = 1; }
  def : WriteRes<WriteShiftVar, [It2UnitI]>   { let Latency = 2; }
  def : WriteRes<WriteMMI,      [It2UnitI]>   { let Latency = 3; }
  def : WriteRes<WriteMul,      [It2UnitI0]>  { let Latency = 3; }
  def : WriteRes<WriteMovToBr,  [It2UnitI]>   { let Latency = 1; }
  def : WriteRes<WriteMovFromBr,[It2UnitI]>   { let Latency = 2; }
  def : ReadAdvance<ReadMM, -2, [WriteALU, WriteShlAdd, WriteShift, WriteLoad, WriteLoadFill]>;

  // Memory M-unit (1-cycle L1D int load, 6-cycle L2D FP load, 5-cyc getf, 6-cyc setf).
  def : WriteRes<WriteLoad,     [It2UnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteLoadFill, [It2UnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteAdr,      []>           { let Latency = 1; let NumMicroOps = 0; }
  def : WriteRes<WriteStore,    [It2UnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteAtomic,   [It2UnitMLd]> { let Latency = 5; }
  def : WriteRes<WriteFPLoad,     [It2UnitM]>   { let Latency = 6; }
  def : WriteRes<WriteFPLoadPair, [It2UnitMLd]> { let Latency = 6; }
  def : WriteRes<WriteFPLoad2,    []>           { let Latency = 6; let NumMicroOps = 0; }
  def : WriteRes<WriteFPStore,  [It2UnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteGetf,     [It2UnitMLd]> { let Latency = 5; }
  def : WriteRes<WriteSetf,     [It2UnitM]>   { let Latency = 6; }
  def : WriteRes<WriteAlloc,    [It2UnitMLd]> { let Latency = 1; let BeginGroup = 1; }

  // Floating-point F-unit (fixed 4-cycle FMAC / XMA / FMISC).
  def : WriteRes<WriteFMAC,     [It2UnitF]>   { let Latency = 4; }
  def : WriteRes<WriteXMA,      [It2UnitF]>   { let Latency = 4; }
  def : WriteRes<WriteFPMisc,   [It2UnitF]>   { let Latency = 4; }
  def : WriteRes<WriteFPCmp,    [It2UnitF]>   { let Latency = 2; }
  def : WriteRes<WriteFPCmp2,   []>           { let Latency = 2; let NumMicroOps = 0; }
  def : WriteRes<WriteFPRec,    [It2UnitF]>   { let Latency = 4; }
  def : WriteRes<WriteDivRem2,  []> { let Latency = 4; let NumMicroOps = 0; }

  // Branch, X-unit, system, NOP.
  def : WriteRes<WriteBr,       [It2UnitB]>   { let Latency = 1; let EndGroup = 1; }
  def : WriteRes<WriteMovl,     [It2UnitI]>   { let Latency = 1; let NumMicroOps = 2; }
  def : WriteRes<WriteSys,      [It2UnitM]>   { let Latency = 3; }
  def : WriteRes<WriteSysI,     [It2UnitI]>   { let Latency = 2; }
  def : WriteRes<WriteSysF,     [It2UnitF]>   { let Latency = 4; }
  def : WriteRes<WriteSysB,     [It2UnitB]>   { let Latency = 2; }
  def : WriteRes<WriteNop,      []>           { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[WriteALU], (instrs COPY)>;
}

//===----------------------------------------------------------------------===//
// 3. Intel Itanium 2 9000/9100 (Montecito / Montvale) — 6-Wide Dual-Core EPIC
//===----------------------------------------------------------------------===//

def MontecitoModel : SchedMachineModel {
  let IssueWidth = 6;        // 2 bundles (6 syllables) per cycle.
  let MicroOpBufferSize = 0; // Strictly in-order 8-stage EPIC pipeline.
  let LoadLatency = 1;       // 1-cycle L1D integer load.
  let HighLatency = 6;       // 6-cycle split L2D FP load latency.
  let MispredictPenalty = 6;
  let PostRAScheduler = 1;
  let CompleteModel = 1;
  let Itineraries = IA64Itineraries;
}

let SchedModel = MontecitoModel in {
  let BufferSize = 0 in {
    def MontUnitMLd : ProcResource<2>;
    def MontUnitMSt : ProcResource<2>;
    def MontUnitI0  : ProcResource<1>;
    def MontUnitI1  : ProcResource<1>;
    def MontUnitF   : ProcResource<2>;
    def MontUnitB   : ProcResource<3>;
  }

  def MontUnitI   : ProcResGroup<[MontUnitI0, MontUnitI1]>;
  def MontUnitM   : ProcResGroup<[MontUnitMLd, MontUnitMSt]>;
  def MontUnitA   : ProcResGroup<[MontUnitMLd, MontUnitMSt, MontUnitI0, MontUnitI1]>;

  def : WriteRes<WriteALU,      [MontUnitA]>   { let Latency = 1; }
  def : WriteRes<WriteShlAdd,   [MontUnitA]>   { let Latency = 1; }
  def : WriteRes<WriteMMALU,    [MontUnitA]>   { let Latency = 3; }
  def : WriteRes<WriteCmp,      [MontUnitA]>   { let Latency = 1; }
  def : WriteRes<WriteCmp2,     []>            { let Latency = 1; let NumMicroOps = 0; }

  def : WriteRes<WriteCmpI,     [MontUnitI]>   { let Latency = 1; }
  def : WriteRes<WriteShift,    [MontUnitI]>   { let Latency = 1; }
  def : WriteRes<WriteShiftVar, [MontUnitI]>   { let Latency = 2; }
  def : WriteRes<WriteMMI,      [MontUnitI]>   { let Latency = 3; }
  def : WriteRes<WriteMul,      [MontUnitI0]>  { let Latency = 3; }
  def : WriteRes<WriteMovToBr,  [MontUnitI]>   { let Latency = 1; }
  def : WriteRes<WriteMovFromBr,[MontUnitI]>   { let Latency = 2; }
  def : ReadAdvance<ReadMM, -2, [WriteALU, WriteShlAdd, WriteShift, WriteLoad, WriteLoadFill]>;

  def : WriteRes<WriteLoad,     [MontUnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteLoadFill, [MontUnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteAdr,      []>            { let Latency = 1; let NumMicroOps = 0; }
  def : WriteRes<WriteStore,    [MontUnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteAtomic,   [MontUnitMLd]> { let Latency = 5; }
  def : WriteRes<WriteFPLoad,     [MontUnitM]>   { let Latency = 6; }
  def : WriteRes<WriteFPLoadPair, [MontUnitMLd]> { let Latency = 6; }
  def : WriteRes<WriteFPLoad2,    []>            { let Latency = 6; let NumMicroOps = 0; }
  def : WriteRes<WriteFPStore,  [MontUnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteGetf,     [MontUnitMLd]> { let Latency = 5; }
  def : WriteRes<WriteSetf,     [MontUnitM]>   { let Latency = 6; }
  def : WriteRes<WriteAlloc,    [MontUnitMLd]> { let Latency = 1; let BeginGroup = 1; }

  def : WriteRes<WriteFMAC,     [MontUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteXMA,      [MontUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteFPMisc,   [MontUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteFPCmp,    [MontUnitF]>   { let Latency = 2; }
  def : WriteRes<WriteFPCmp2,   []>            { let Latency = 2; let NumMicroOps = 0; }
  def : WriteRes<WriteFPRec,    [MontUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteDivRem2,  []> { let Latency = 4; let NumMicroOps = 0; }

  def : WriteRes<WriteBr,       [MontUnitB]>   { let Latency = 1; let EndGroup = 1; }
  def : WriteRes<WriteMovl,     [MontUnitI]>   { let Latency = 1; let NumMicroOps = 2; }
  def : WriteRes<WriteSys,      [MontUnitM]>   { let Latency = 3; }
  def : WriteRes<WriteSysI,     [MontUnitI]>   { let Latency = 2; }
  def : WriteRes<WriteSysF,     [MontUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteSysB,     [MontUnitB]>   { let Latency = 2; }
  def : WriteRes<WriteNop,      []>            { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[WriteALU], (instrs COPY)>;
}

//===----------------------------------------------------------------------===//
// 4. Intel Itanium 9300 (Tukwila) — 6-Wide Quad-Core EPIC
//===----------------------------------------------------------------------===//

def TukwilaModel : SchedMachineModel {
  let IssueWidth = 6;        // 2 bundles (6 syllables) per cycle.
  let MicroOpBufferSize = 0; // Strictly in-order 8-stage EPIC pipeline.
  let LoadLatency = 1;       // 1-cycle L1D integer load.
  let HighLatency = 6;       // 6-cycle L2D FP load / setf latency (9300 SDM Table 2-6).
  let MispredictPenalty = 6;
  let PostRAScheduler = 1;
  let CompleteModel = 1;
  let Itineraries = IA64Itineraries;
}

let SchedModel = TukwilaModel in {
  let BufferSize = 0 in {
    def TukUnitMLd : ProcResource<2>; // M0, M1: integer loads, ldfp*, ALU
    def TukUnitMSt : ProcResource<2>; // M2, M3: stores, getf/setf (Table 2-5), ALU
    def TukUnitI0  : ProcResource<1>; // I0: pmpy2/pmpyshr2 (Table 2-4), mux, shifts, MM, ALU
    def TukUnitI1  : ProcResource<1>; // I1: unpack/mix/shifts, MM, ALU
    def TukUnitF   : ProcResource<2>; // F0, F1: 4-cycle FMAC / XMA
    def TukUnitB   : ProcResource<3>; // B0, B1, B2: branch units
  }

  def TukUnitI   : ProcResGroup<[TukUnitI0, TukUnitI1]>;
  def TukUnitM   : ProcResGroup<[TukUnitMLd, TukUnitMSt]>;
  def TukUnitA   : ProcResGroup<[TukUnitMLd, TukUnitMSt, TukUnitI0, TukUnitI1]>;

  // Table 2-6 bypass latencies: ALU=1, MM->ALU=3, MM->MM=2, ALU/Load->MM=3, getf->MM=6.
  def : WriteRes<WriteALU,      [TukUnitA]>   { let Latency = 1; }
  def : WriteRes<WriteShlAdd,   [TukUnitA]>   { let Latency = 1; }
  def : WriteRes<WriteMMALU,    [TukUnitA]>   { let Latency = 3; }
  def : WriteRes<WriteCmp,      [TukUnitA]>   { let Latency = 1; }
  def : WriteRes<WriteCmp2,     []>           { let Latency = 1; let NumMicroOps = 0; }

  def : WriteRes<WriteCmpI,     [TukUnitI]>   { let Latency = 1; }
  def : WriteRes<WriteShift,    [TukUnitI]>   { let Latency = 1; }
  def : WriteRes<WriteShiftVar, [TukUnitI]>   { let Latency = 2; }
  def : WriteRes<WriteMMI,      [TukUnitI]>   { let Latency = 3; }
  def : WriteRes<WriteMul,      [TukUnitI0]>  { let Latency = 3; }
  def : WriteRes<WriteMovToBr,  [TukUnitI]>   { let Latency = 1; }
  def : WriteRes<WriteMovFromBr,[TukUnitI]>   { let Latency = 2; }
  def : ReadAdvance<ReadMM, -2, [WriteALU, WriteShlAdd, WriteShift, WriteLoad, WriteLoadFill]>;

  def : WriteRes<WriteLoad,     [TukUnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteLoadFill, [TukUnitMLd]> { let Latency = 1; }
  def : WriteRes<WriteAdr,      []>           { let Latency = 1; let NumMicroOps = 0; }
  def : WriteRes<WriteStore,    [TukUnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteAtomic,   [TukUnitMLd]> { let Latency = 5; }
  def : WriteRes<WriteFPLoad,     [TukUnitM]>   { let Latency = 6; }
  def : WriteRes<WriteFPLoadPair, [TukUnitMLd]> { let Latency = 6; }
  def : WriteRes<WriteFPLoad2,    []>           { let Latency = 6; let NumMicroOps = 0; }
  def : WriteRes<WriteFPStore,  [TukUnitMSt]> { let Latency = 1; }
  def : WriteRes<WriteGetf,     [TukUnitMSt]> { let Latency = 5; }
  def : WriteRes<WriteSetf,     [TukUnitMSt]> { let Latency = 6; }
  def : WriteRes<WriteAlloc,    [TukUnitMLd]> { let Latency = 1; let BeginGroup = 1; }

  def : WriteRes<WriteFMAC,     [TukUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteXMA,      [TukUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteFPMisc,   [TukUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteFPCmp,    [TukUnitF]>   { let Latency = 2; }
  def : WriteRes<WriteFPCmp2,   []>           { let Latency = 2; let NumMicroOps = 0; }
  def : WriteRes<WriteFPRec,    [TukUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteDivRem2,  []> { let Latency = 4; let NumMicroOps = 0; }

  def : WriteRes<WriteBr,       [TukUnitB]>   { let Latency = 1; let EndGroup = 1; }
  def : WriteRes<WriteMovl,     [TukUnitI]>   { let Latency = 1; let NumMicroOps = 2; }
  def : WriteRes<WriteSys,      [TukUnitM]>   { let Latency = 3; }
  def : WriteRes<WriteSysI,     [TukUnitI]>   { let Latency = 2; }
  def : WriteRes<WriteSysF,     [TukUnitF]>   { let Latency = 4; }
  def : WriteRes<WriteSysB,     [TukUnitB]>   { let Latency = 2; }
  def : WriteRes<WriteNop,      []>           { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[WriteALU], (instrs COPY)>;
}

//===----------------------------------------------------------------------===//
// 5. Intel Itanium 9500 (Poulson / Kittson) — 12-Wide (4 Bundles/Cycle) EPIC
//    Backend pipelines (327132-001 Table 2-2):
//      2M (M0, M1) + 2I (I0, I1) + 2A (A0, A1) + 2F (F0, F1) + 3B (B0-B2) + 1N
//===----------------------------------------------------------------------===//

def PoulsonModel : SchedMachineModel {
  let IssueWidth = 12;       // 4 bundles (12 syllables) issue & retire per cycle.
  let MicroOpBufferSize = 0; // Strictly in-order 11-stage (4 FE + 7 BE) EPIC.
  let LoadLatency = 1;       // 1-cycle FLD integer load (Table 2-12, 2-25).
  let HighLatency = 9;       // 9-cycle MLD FP load / setf latency (Table 2-13, 2-26).
  let MispredictPenalty = 8; // 11-stage replay-based pipeline.
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

let SchedModel = PoulsonModel in {
  let BufferSize = 0 in {
    def PoulsonUnitM  : ProcResource<2>; // M0, M1 (memory + 1-cycle ALU)
    def PoulsonUnitI0 : ProcResource<1>; // I0 (ALU, MM, shift, misc I, IMUL)
    def PoulsonUnitI1 : ProcResource<1>; // I1 (ALU, MM, shift, misc I)
    def PoulsonUnitA  : ProcResource<2>; // A0, A1 (1-cycle ALU, 2-cycle MM ALU)
    def PoulsonUnitF  : ProcResource<2>; // F0, F1 (6-cycle FMAC & FMISC)
    def PoulsonUnitB  : ProcResource<3>; // B0, B1, B2 (branch units)
  }

  // Strict containment hierarchy for TableGen verifyProcResourceGroups:
  // PoulsonUnitI ⊂ PoulsonUnitMMALU ⊂ PoulsonUnitALU.
  def PoulsonUnitI     : ProcResGroup<[PoulsonUnitI0, PoulsonUnitI1]>;
  def PoulsonUnitMMALU : ProcResGroup<[PoulsonUnitI0, PoulsonUnitI1,
                                       PoulsonUnitA]>;
  def PoulsonUnitALU   : ProcResGroup<[PoulsonUnitM, PoulsonUnitI0,
                                       PoulsonUnitI1, PoulsonUnitA]>;

  // Integer ALU & compare (Table 2-3 & Table 2-12: 6 ALU ports; A9/A10 on I+A).
  def : WriteRes<WriteALU,      [PoulsonUnitALU]>   { let Latency = 1; }
  def : WriteRes<WriteShlAdd,   [PoulsonUnitALU]>   { let Latency = 1; }
  def : WriteRes<WriteMMALU,    [PoulsonUnitMMALU]> { let Latency = 2; }
  def : WriteRes<WriteCmp,      [PoulsonUnitALU]>   { let Latency = 1; }
  def : WriteRes<WriteCmp2,     []>                 { let Latency = 1; let NumMicroOps = 0; }

  // Integer I-unit (Table 2-4 & Table 2-12: IMUL is I0-only, 4 cycles).
  def : WriteRes<WriteCmpI,     [PoulsonUnitI]>     { let Latency = 1; }
  def : WriteRes<WriteShift,    [PoulsonUnitI]>     { let Latency = 1; }
  def : WriteRes<WriteShiftVar, [PoulsonUnitI]>     { let Latency = 2; }
  def : WriteRes<WriteMMI,      [PoulsonUnitI]>     { let Latency = 2; }
  def : WriteRes<WriteMul,      [PoulsonUnitI0]>    { let Latency = 4; }
  def : ReadAdvance<ReadMM, 0>;
  def : WriteRes<WriteMovToBr,  [PoulsonUnitI]>     { let Latency = 1; }
  def : WriteRes<WriteMovFromBr,[PoulsonUnitI]>     { let Latency = 2; }

  // Memory M-unit (Tables 2-5, 2-12, 2-13, 2-25, 2-26).
  def : WriteRes<WriteLoad,     [PoulsonUnitM]>     { let Latency = 1; }
  def : WriteRes<WriteLoadFill, [PoulsonUnitM]>     { let Latency = 2; }
  def : WriteRes<WriteAdr,      []>                 { let Latency = 1; let NumMicroOps = 0; }
  def : WriteRes<WriteStore,    [PoulsonUnitM]>     { let Latency = 1; }
  def : WriteRes<WriteAtomic,   [PoulsonUnitM]>     { let Latency = 8; }
  def : WriteRes<WriteFPLoad,     [PoulsonUnitM]>     { let Latency = 9; }
  def : WriteRes<WriteFPLoadPair, [PoulsonUnitM]>     { let Latency = 9; }
  def : WriteRes<WriteFPLoad2,    []>                 { let Latency = 9; let NumMicroOps = 0; }
  def : WriteRes<WriteFPStore,  [PoulsonUnitM]>     { let Latency = 1; }
  def : WriteRes<WriteGetf,     [PoulsonUnitM]>     { let Latency = 8; }
  def : WriteRes<WriteSetf,     [PoulsonUnitM]>     { let Latency = 9; }
  def : WriteRes<WriteAlloc,    [PoulsonUnitM]>     { let Latency = 1; let BeginGroup = 1; }

  // Floating-point F-unit (Table 2-6, Table 2-13, Table 2-14: 6-cycle FMAC/FMISC).
  def : WriteRes<WriteFMAC,     [PoulsonUnitF]>     { let Latency = 6; }
  def : WriteRes<WriteXMA,      [PoulsonUnitF]>     { let Latency = 6; }
  def : WriteRes<WriteFPMisc,   [PoulsonUnitF]>     { let Latency = 6; }
  def : WriteRes<WriteFPCmp,    [PoulsonUnitF]>     { let Latency = 3; }
  def : WriteRes<WriteFPCmp2,   []>                 { let Latency = 3; let NumMicroOps = 0; }
  def : WriteRes<WriteFPRec,    [PoulsonUnitF]>     { let Latency = 6; }
  def : WriteRes<WriteDivRem2,  []> { let Latency = 6; let NumMicroOps = 0; }

  // Branch, X-unit, system, squashed N-port NOP.
  def : WriteRes<WriteBr,       [PoulsonUnitB]>     { let Latency = 1; let EndGroup = 1; }
  def : WriteRes<WriteMovl,     [PoulsonUnitI]>     { let Latency = 1; let NumMicroOps = 2; }
  def : WriteRes<WriteSys,      [PoulsonUnitM]>     { let Latency = 3; }
  def : WriteRes<WriteSysI,     [PoulsonUnitI]>     { let Latency = 2; }
  def : WriteRes<WriteSysF,     [PoulsonUnitF]>     { let Latency = 6; }
  def : WriteRes<WriteSysB,     [PoulsonUnitB]>     { let Latency = 2; }
  def : WriteRes<WriteNop,      []>                 { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[WriteALU], (instrs COPY)>;
}
