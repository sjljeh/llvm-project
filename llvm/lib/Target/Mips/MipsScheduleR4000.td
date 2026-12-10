//=- MipsScheduleR4000.td - R4000/R4400 Scheduling Model ----*- tablegen -*-=//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Scheduling model for the MIPS R4000/R4400 8-stage superpipelined in-order
// microprocessor family (R4000, R4200, R4400, R4600).
//
//===----------------------------------------------------------------------===//

def MipsR4000Model : SchedMachineModel {
  int IssueWidth = 1;
  int MicroOpBufferSize = 0; // In-order superpipelined
  int LoadLatency = 3;       // 2-cycle load delay slot (3-cycle load-to-use)
  int MispredictPenalty = 4;
  int HighLatency = 36;

  let CompleteModel = 0;
  let PostRAScheduler = 1;
  let FullInstRWOverlapCheck = 1;
}

let SchedModel = MipsR4000Model in {

let BufferSize = 0 in {
  def R4000ALU : ProcResource<1>;
  def R4000MDU : ProcResource<1>;
  def R4000LSU : ProcResource<1>;
  def R4000FPU : ProcResource<1>;
}

def R4000WriteALU : SchedWriteRes<[R4000ALU]> { let Latency = 1; }
def R4000WriteJump : SchedWriteRes<[R4000ALU]> { let Latency = 1; }
def R4000WriteJumpAndLink : SchedWriteRes<[R4000ALU]> { let Latency = 2; }
def R4000WriteTrap : SchedWriteRes<[R4000ALU]> { let Latency = 1; }
def R4000WriteLoad : SchedWriteRes<[R4000LSU]> { let Latency = 3; }
def R4000WriteStore : SchedWriteRes<[R4000LSU]> { let Latency = 1; }
def R4000WriteStoreSC : SchedWriteRes<[R4000LSU]> { let Latency = 3; }
def R4000WriteSync : SchedWriteRes<[R4000LSU]> { let Latency = 4; }

def R4000WriteMul : SchedWriteRes<[R4000MDU]> {
  let Latency = 10;
  let ReleaseAtCycles = [10];
}
def R4000WriteDMul : SchedWriteRes<[R4000MDU]> {
  let Latency = 20;
  let ReleaseAtCycles = [20];
}
def R4000WriteDiv : SchedWriteRes<[R4000MDU]> {
  let Latency = 69;
  let ReleaseAtCycles = [69];
}
def R4000WriteDDiv : SchedWriteRes<[R4000MDU]> {
  let Latency = 133;
  let ReleaseAtCycles = [133];
}
def R4000WriteMFHILO : SchedWriteRes<[R4000ALU]> { let Latency = 3; }
def R4000WriteMTHILO : SchedWriteRes<[R4000ALU]> { let Latency = 1; }

def R4000WriteFPULoad : SchedWriteRes<[R4000LSU]> { let Latency = 3; }
def R4000WriteFPUStore : SchedWriteRes<[R4000LSU]> { let Latency = 1; }
def R4000WriteFPUMove : SchedWriteRes<[R4000FPU]> { let Latency = 2; }
def R4000WriteFPUShort : SchedWriteRes<[R4000FPU]> { let Latency = 2; }
def R4000WriteFPUCmp : SchedWriteRes<[R4000FPU]> { let Latency = 3; }
def R4000WriteFPUAdd : SchedWriteRes<[R4000FPU]> { let Latency = 4; }
def R4000WriteFPUMulS : SchedWriteRes<[R4000FPU]> {
  let Latency = 7;
  let ReleaseAtCycles = [4];
}
def R4000WriteFPUMulD : SchedWriteRes<[R4000FPU]> {
  let Latency = 8;
  let ReleaseAtCycles = [4];
}
def R4000WriteFPUDivS : SchedWriteRes<[R4000FPU]> {
  let Latency = 23;
  let ReleaseAtCycles = [23];
}
def R4000WriteFPUDivD : SchedWriteRes<[R4000FPU]> {
  let Latency = 36;
  let ReleaseAtCycles = [36];
}
def R4000WriteFPUSqrtS : SchedWriteRes<[R4000FPU]> {
  let Latency = 54;
  let ReleaseAtCycles = [54];
}
def R4000WriteFPUSqrtD : SchedWriteRes<[R4000FPU]> {
  let Latency = 112;
  let ReleaseAtCycles = [112];
}

// Integer ALU
def : InstRW<[R4000WriteALU],
             (instrs ADD, ADDi, ADDiu, ADDu, AND, ANDi, COPY, LEA_ADDiu, LUi,
                     NOP, NOR, OR, ORi, SLL, SLLV, SLT, SLTi, SLTiu, SLTu, SRA,
                     SRAV, SRL, SRLV, SUB, SUBu, XOR, XORi, AND64, ANDi64, DADD,
                     DADDi, DADDiu, DADDu, DSLL, DSLL32, DSLL64_32, DSLLV, DSRA,
                     DSRA32, DSRAV, DSRL, DSRL32, DSRLV, DSUB, DSUBu,
                     LEA_ADDiu64, LUi64, NOR64, OR64, ORi64, SLL64_32, SLL64_64,
                     SLT64, SLTi64, SLTiu64, SLTu64, XOR64, XORi64)>;

// Integer Multiply / Divide
def : InstRW<[R4000WriteMul], (instrs MULT, MULTu, PseudoMULT, PseudoMULTu)>;
def : InstRW<[R4000WriteDMul],
             (instrs DMULT, DMULTu, PseudoDMULT, PseudoDMULTu)>;
def : InstRW<[R4000WriteDiv], (instrs SDIV, UDIV, PseudoSDIV, PseudoUDIV)>;
def : InstRW<[R4000WriteDDiv], (instrs DSDIV, DUDIV, PseudoDSDIV, PseudoDUDIV)>;
def : InstRW<[R4000WriteMFHILO],
             (instrs MFHI, MFLO, PseudoMFHI, PseudoMFLO, MFHI64, MFLO64,
                     PseudoMFHI64, PseudoMFLO64)>;
def : InstRW<[R4000WriteMTHILO],
             (instrs MTHI, MTLO, PseudoMTLOHI, MTHI64, MTLO64, PseudoMTLOHI64)>;

// Branches & Traps
def : InstRW<[R4000WriteJump],
             (instrs B, BAL, BAL_BR, BEQ, BEQL, BGEZ, BGEZL, BGTZ, BGTZL, BLEZ,
                     BLEZL, BLTZ, BLTZL, BNE, BNEL, J, JR, ERET, ERet, TAILCALL,
                     TAILCALLREG, PseudoIndirectBranch, PseudoReturn, RetRA,
                     BEQ64, BEQL64, BGEZ64, BGTZ64, BLEZ64, BLTZ64, BNE64, JR64,
                     TAILCALLREG64, PseudoReturn64, PseudoIndirectBranch64)>;
def : InstRW<[R4000WriteJumpAndLink],
             (instrs BGEZAL, BGEZALL, BLTZAL, BLTZALL, JAL, JALR, JALRPseudo,
                     JALR64, JALR64Pseudo)>;
def : InstRW<[R4000WriteTrap],
             (instrs BREAK, SYSCALL, TEQ, TEQI, TGE, TGEI, TGEIU, TGEU, TLT,
                     TLTI, TLTU, TTLTIU, TNE, TNEI, TRAP)>;

// Loads & Stores
def : InstRW<[R4000WriteLoad],
             (instrs LB, LBu, LH, LHu, LW, LWL, LWR, LL, LD, LWu, LB64, LBu64,
                     LH64, LHu64, LW64, LWL64, LWR64, LDL, LDR, LL64, LLD)>;
def : InstRW<[R4000WriteStore],
             (instrs SB, SH, SW, SWL, SWR, SD, SB64, SH64, SW64, SWL64, SWR64,
                     SDL, SDR)>;
def : InstRW<[R4000WriteStoreSC], (instrs SC, SC64, SCD)>;
def : InstRW<[R4000WriteSync], (instrs SYNC, CACHE)>;

// Floating-Point Pipeline
def : InstRW<[R4000WriteFPULoad], (instrs LWC1, LDC1, LDC164)>;
def : InstRW<[R4000WriteFPUStore], (instrs SWC1, SDC1, SDC164)>;
def : InstRW<[R4000WriteFPUMove],
             (instrs MFC1, MFC1_D64, MTC1, MTC1_D64, DMFC1, DMTC1, CFC1, CTC1,
                     BuildPairF64, BuildPairF64_64, ExtractElementF64,
                     ExtractElementF64_64)>;
def : InstRW<[R4000WriteFPUShort],
             (instrs FABS_S, FABS_D32, FABS_D64, FNEG_S, FNEG_D32, FNEG_D64,
                     FMOV_S, FMOV_D32, FMOV_D64)>;
def : InstRW<[R4000WriteFPUCmp],
             (instrs FCMP_S32, FCMP_D32, FCMP_D64, BC1F, BC1T, BC1FL, BC1TL)>;
def : InstRW<[R4000WriteFPUCmp], (instregex "C_[A-Z]+_(S|D32|D64)$")>;
def : InstRW<[R4000WriteFPUAdd],
             (instrs FADD_S, FADD_D32, FADD_D64, FSUB_S, FSUB_D32, FSUB_D64,
                     CVT_D32_S, CVT_D32_W, CVT_D64_L, CVT_D64_S, CVT_D64_W,
                     CVT_L_D64, CVT_L_S, CVT_S_D32, CVT_S_D64, CVT_S_L, CVT_S_W,
                     CVT_W_D32, CVT_W_D64, CVT_W_S, CEIL_L_D64, CEIL_L_S,
                     CEIL_W_D32, CEIL_W_D64, CEIL_W_S, FLOOR_L_D64, FLOOR_L_S,
                     FLOOR_W_D32, FLOOR_W_D64, FLOOR_W_S, ROUND_L_D64,
                     ROUND_L_S, ROUND_W_D32, ROUND_W_D64, ROUND_W_S,
                     TRUNC_L_D64, TRUNC_L_S, TRUNC_W_D32, TRUNC_W_D64,
                     TRUNC_W_S, PseudoCVT_D32_W, PseudoCVT_D64_L,
                     PseudoCVT_D64_W, PseudoCVT_S_L, PseudoCVT_S_W)>;
def : InstRW<[R4000WriteFPUMulS], (instrs FMUL_S)>;
def : InstRW<[R4000WriteFPUMulD], (instrs FMUL_D32, FMUL_D64)>;
def : InstRW<[R4000WriteFPUDivS], (instrs FDIV_S)>;
def : InstRW<[R4000WriteFPUDivD], (instrs FDIV_D32, FDIV_D64)>;
def : InstRW<[R4000WriteFPUSqrtS], (instrs FSQRT_S)>;
def : InstRW<[R4000WriteFPUSqrtD], (instrs FSQRT_D32, FSQRT_D64)>;

} // SchedModel = MipsR4000Model
