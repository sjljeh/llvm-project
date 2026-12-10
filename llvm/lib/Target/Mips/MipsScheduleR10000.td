//=- MipsScheduleR10000.td - R10000 Scheduling Model ---------*- tablegen -*-=//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Scheduling model for the MIPS R10000 4-way out-of-order superscalar
// microprocessor (MIPS IV ISA).
//
// Pipeline organization per the MIPS R10000 Microprocessor User's Manual:
// - 4-wide fetch/decode/graduate, 32-entry active list
// - 2 integer ALUs (16-entry integer queue), 1-cycle latency
// - 1 load/store address unit (16-entry address queue), 2-cycle L1 hit latency
// - 1 FP adder (16-entry FP queue), 2-cycle latency
// - 1 FP multiplier, 2-cycle mul latency (4-cycle fused madd/msub)
// - Dedicated FP divider and square-root units
//
//===----------------------------------------------------------------------===//

def MipsR10000Model : SchedMachineModel {
  int IssueWidth = 4;
  int MicroOpBufferSize = 32; // 32-entry active list
  int LoadLatency = 2;        // 2-cycle L1 data cache hit latency
  int MispredictPenalty = 6;
  int HighLatency = 35;

  let CompleteModel = 0;
  let PostRAScheduler = 1;
  let FullInstRWOverlapCheck = 1;
}

let SchedModel = MipsR10000Model in {

def R10000ALU : ProcResource<2> { let BufferSize = 16; }
def R10000MDU : ProcResource<1> { let BufferSize = 1; }
def R10000LSU : ProcResource<1> { let BufferSize = 16; }
def R10000FPAdd : ProcResource<1> { let BufferSize = 16; }
def R10000FPMul : ProcResource<1> { let BufferSize = 16; }
def R10000FPDiv : ProcResource<1> { let BufferSize = 1; }
def R10000FPSqrt : ProcResource<1> { let BufferSize = 1; }

def R10000WriteALU : SchedWriteRes<[R10000ALU]> { let Latency = 1; }
def R10000WriteJump : SchedWriteRes<[R10000ALU]> { let Latency = 1; }
def R10000WriteJumpAndLink : SchedWriteRes<[R10000ALU]> { let Latency = 2; }
def R10000WriteTrap : SchedWriteRes<[R10000ALU]> { let Latency = 1; }

def R10000WriteLoad : SchedWriteRes<[R10000LSU]> { let Latency = 2; }
def R10000WriteFPULoad : SchedWriteRes<[R10000LSU]> { let Latency = 3; }
def R10000WriteStore : SchedWriteRes<[R10000LSU]> { let Latency = 1; }
def R10000WriteStoreSC : SchedWriteRes<[R10000LSU]> { let Latency = 2; }
def R10000WritePref : SchedWriteRes<[R10000LSU]> { let Latency = 1; }
def R10000WriteSync : SchedWriteRes<[R10000LSU]> { let Latency = 4; }

def R10000WriteMul : SchedWriteRes<[R10000MDU]> {
  let Latency = 6;
  let ReleaseAtCycles = [6];
}
def R10000WriteDMul : SchedWriteRes<[R10000MDU]> {
  let Latency = 10;
  let ReleaseAtCycles = [10];
}
def R10000WriteDiv : SchedWriteRes<[R10000MDU]> {
  let Latency = 35;
  let ReleaseAtCycles = [35];
}
def R10000WriteDDiv : SchedWriteRes<[R10000MDU]> {
  let Latency = 67;
  let ReleaseAtCycles = [67];
}
def R10000WriteMFHILO : SchedWriteRes<[R10000ALU]> { let Latency = 1; }
def R10000WriteMTHILO : SchedWriteRes<[R10000ALU]> { let Latency = 1; }

def R10000WriteFPUMove : SchedWriteRes<[R10000ALU]> { let Latency = 2; }
def R10000WriteFPUAdd : SchedWriteRes<[R10000FPAdd]> { let Latency = 2; }
def R10000WriteFPUCmp : SchedWriteRes<[R10000FPAdd]> { let Latency = 2; }
def R10000WriteFPUMul : SchedWriteRes<[R10000FPMul]> { let Latency = 2; }
def R10000WriteFPUMAdd : SchedWriteRes<[R10000FPMul]> { let Latency = 4; }
def R10000WriteFPUDivS : SchedWriteRes<[R10000FPDiv]> {
  let Latency = 12;
  let ReleaseAtCycles = [12];
}
def R10000WriteFPUDivD : SchedWriteRes<[R10000FPDiv]> {
  let Latency = 19;
  let ReleaseAtCycles = [19];
}
def R10000WriteFPUSqrtS : SchedWriteRes<[R10000FPSqrt]> {
  let Latency = 18;
  let ReleaseAtCycles = [18];
}
def R10000WriteFPUSqrtD : SchedWriteRes<[R10000FPSqrt]> {
  let Latency = 33;
  let ReleaseAtCycles = [33];
}

// Integer ALU (including MIPS IV conditional moves)
def : InstRW<[R10000WriteALU],
             (instrs ADD, ADDi, ADDiu, ADDu, AND, ANDi, COPY, LEA_ADDiu, LUi,
                     NOP, NOR, OR, ORi, SLL, SLLV, SLT, SLTi, SLTiu, SLTu, SRA,
                     SRAV, SRL, SRLV, SUB, SUBu, XOR, XORi, AND64, ANDi64, DADD,
                     DADDi, DADDiu, DADDu, DSLL, DSLL32, DSLL64_32, DSLLV, DSRA,
                     DSRA32, DSRAV, DSRL, DSRL32, DSRLV, DSUB, DSUBu,
                     LEA_ADDiu64, LUi64, NOR64, OR64, ORi64, SLL64_32, SLL64_64,
                     SLT64, SLTi64, SLTiu64, SLTu64, XOR64, XORi64, MOVN_I_I,
                     MOVZ_I_I, MOVN_I_I64, MOVN_I64_I, MOVN_I64_I64, MOVZ_I_I64,
                     MOVZ_I64_I, MOVZ_I64_I64, MOVF_I, MOVT_I, MOVF_I64,
                     MOVT_I64)>;

// Integer Multiply / Divide
def : InstRW<[R10000WriteMul], (instrs MULT, MULTu, PseudoMULT, PseudoMULTu)>;
def : InstRW<[R10000WriteDMul],
             (instrs DMULT, DMULTu, PseudoDMULT, PseudoDMULTu)>;
def : InstRW<[R10000WriteDiv], (instrs SDIV, UDIV, PseudoSDIV, PseudoUDIV)>;
def : InstRW<[R10000WriteDDiv],
             (instrs DSDIV, DUDIV, PseudoDSDIV, PseudoDUDIV)>;
def : InstRW<[R10000WriteMFHILO],
             (instrs MFHI, MFLO, PseudoMFHI, PseudoMFLO, MFHI64, MFLO64,
                     PseudoMFHI64, PseudoMFLO64)>;
def : InstRW<[R10000WriteMTHILO],
             (instrs MTHI, MTLO, PseudoMTLOHI, MTHI64, MTLO64, PseudoMTLOHI64)>;

// Branches & Traps
def : InstRW<[R10000WriteJump],
             (instrs B, BAL, BAL_BR, BEQ, BEQL, BGEZ, BGEZL, BGTZ, BGTZL, BLEZ,
                     BLEZL, BLTZ, BLTZL, BNE, BNEL, J, JR, ERET, ERet, TAILCALL,
                     TAILCALLREG, PseudoIndirectBranch, PseudoReturn, RetRA,
                     BEQ64, BEQL64, BGEZ64, BGTZ64, BLEZ64, BLTZ64, BNE64, JR64,
                     TAILCALLREG64, PseudoReturn64, PseudoIndirectBranch64)>;
def : InstRW<[R10000WriteJumpAndLink],
             (instrs BGEZAL, BGEZALL, BLTZAL, BLTZALL, JAL, JALR, JALRPseudo,
                     JALR64, JALR64Pseudo)>;
def : InstRW<[R10000WriteTrap],
             (instrs BREAK, SYSCALL, TEQ, TEQI, TGE, TGEI, TGEIU, TGEU, TLT,
                     TLTI, TLTU, TTLTIU, TNE, TNEI, TRAP)>;

// Loads, Stores & Prefetch
def : InstRW<[R10000WriteLoad],
             (instrs LB, LBu, LH, LHu, LW, LWL, LWR, LL, LD, LWu, LB64, LBu64,
                     LH64, LHu64, LW64, LWL64, LWR64, LDL, LDR, LL64, LLD)>;
def : InstRW<[R10000WriteFPULoad],
             (instrs LWC1, LDC1, LDC164, LWXC1, LDXC1, LDXC164, LUXC1,
                     LUXC164)>;
def : InstRW<[R10000WriteStore],
             (instrs SB, SH, SW, SWL, SWR, SD, SB64, SH64, SW64, SWL64, SWR64,
                     SDL, SDR, SWC1, SDC1, SDC164, SWXC1, SDXC1, SDXC164, SUXC1,
                     SUXC164)>;
def : InstRW<[R10000WriteStoreSC], (instrs SC, SC64, SCD)>;
def : InstRW<[R10000WritePref], (instrs PREF)>;
def : InstRW<[R10000WriteSync], (instrs SYNC, CACHE)>;

// Floating-Point Pipeline
def : InstRW<[R10000WriteFPUMove],
             (instrs MFC1, MFC1_D64, MTC1, MTC1_D64, DMFC1, DMTC1, CFC1, CTC1,
                     BuildPairF64, BuildPairF64_64, ExtractElementF64,
                     ExtractElementF64_64)>;
def : InstRW<[R10000WriteFPUCmp],
             (instrs FCMP_S32, FCMP_D32, FCMP_D64, BC1F, BC1T, BC1FL, BC1TL)>;
def : InstRW<[R10000WriteFPUCmp], (instregex "C_[A-Z]+_(S|D32|D64)$")>;
def : InstRW<[R10000WriteFPUAdd],
             (instrs FABS_S, FABS_D32, FABS_D64, FNEG_S, FNEG_D32, FNEG_D64,
                     FMOV_S, FMOV_D32, FMOV_D64, FADD_S, FADD_D32, FADD_D64,
                     FSUB_S, FSUB_D32, FSUB_D64, CVT_D32_S, CVT_D32_W,
                     CVT_D64_L, CVT_D64_S, CVT_D64_W, CVT_L_D64, CVT_L_S,
                     CVT_S_D32, CVT_S_D64, CVT_S_L, CVT_S_W, CVT_W_D32,
                     CVT_W_D64, CVT_W_S, CEIL_L_D64, CEIL_L_S, CEIL_W_D32,
                     CEIL_W_D64, CEIL_W_S, FLOOR_L_D64, FLOOR_L_S, FLOOR_W_D32,
                     FLOOR_W_D64, FLOOR_W_S, ROUND_L_D64, ROUND_L_S,
                     ROUND_W_D32, ROUND_W_D64, ROUND_W_S, TRUNC_L_D64,
                     TRUNC_L_S, TRUNC_W_D32, TRUNC_W_D64, TRUNC_W_S,
                     PseudoCVT_D32_W, PseudoCVT_D64_L, PseudoCVT_D64_W,
                     PseudoCVT_S_L, PseudoCVT_S_W, MOVF_S, MOVF_D32, MOVF_D64,
                     MOVT_S, MOVT_D32, MOVT_D64, MOVN_I_S, MOVN_I_D32,
                     MOVN_I_D64, MOVZ_I_S, MOVZ_I_D32, MOVZ_I_D64, MOVN_I64_S,
                     MOVN_I64_D64, MOVZ_I64_S, MOVZ_I64_D64)>;
def : InstRW<[R10000WriteFPUMul], (instrs FMUL_S, FMUL_D32, FMUL_D64)>;
def : InstRW<[R10000WriteFPUMAdd],
             (instrs MADD_S, MSUB_S, NMADD_S, NMSUB_S, MADD_D32, MADD_D64,
                     MSUB_D32, MSUB_D64, NMADD_D32, NMADD_D64, NMSUB_D32,
                     NMSUB_D64)>;
def : InstRW<[R10000WriteFPUDivS], (instrs FDIV_S, RECIP_S)>;
def : InstRW<[R10000WriteFPUDivD], (instrs FDIV_D32, FDIV_D64, RECIP_D32,
                                           RECIP_D64)>;
def : InstRW<[R10000WriteFPUSqrtS], (instrs FSQRT_S, RSQRT_S)>;
def : InstRW<[R10000WriteFPUSqrtD], (instrs FSQRT_D32, FSQRT_D64, RSQRT_D32,
                                            RSQRT_D64)>;

} // SchedModel = MipsR10000Model
