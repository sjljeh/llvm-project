//===- AlphaSchedule.td - Alpha Scheduling Definitions -----*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Modern MCSchedModel definitions for the Alpha processor family:
//   - 21064 (EV4)  : 2-wide in-order, 8KB/8KB L1 (21064 HRM Fig. 2-8 / Table 2-4)
//   - 21064A (EV45): 2-wide in-order, 16KB/16KB L1, faster FP divider (21064A HRM)
//   - 21164 (EV5/EV56/PCA56): 4-wide in-order E0/E1/FA/FM (21164 HRM Tables 2-8/2-9)
//   - 21264 (EV6/EV67/EV68) : 4-wide OoO L0/L1/U0/U1/FA/FM (21264 CWG Tables 2-2/2-4)
//   - 21364 (EV7)  : EV68 OoO core + 16-entry MAF, 32-entry victim buffer,
//                    1.75 MB 7-way on-die L2 (12-cycle hit)
//   - 21464 (EV8)  : 8-wide OoO superscalar (256-entry ROB, 8 int / 4 FP pipes)
//
//===----------------------------------------------------------------------===//

// Abstract SchedWrite classes mapped per-subtarget via WriteRes.
def AlphaWriteILoad   : SchedWrite;
def AlphaWriteFLoad   : SchedWrite;
def AlphaWriteIStore  : SchedWrite;
def AlphaWriteFStore  : SchedWrite;
def AlphaWriteIAdd    : SchedWrite;
def AlphaWriteILog    : SchedWrite;
def AlphaWriteICmp    : SchedWrite;
def AlphaWriteIShf    : SchedWrite;
def AlphaWriteISext   : SchedWrite;
def AlphaWriteCMov    : SchedWrite;
def AlphaWriteIMulL   : SchedWrite;
def AlphaWriteIMulQ   : SchedWrite;
def AlphaWriteIMulH   : SchedWrite;
def AlphaWriteIMisc   : SchedWrite;
def AlphaWriteIBr     : SchedWrite;
def AlphaWriteUBr     : SchedWrite;
def AlphaWriteJsr     : SchedWrite;
def AlphaWriteRPCC    : SchedWrite;
def AlphaWriteFAdd    : SchedWrite;
def AlphaWriteFMul    : SchedWrite;
def AlphaWriteFCpys   : SchedWrite;
def AlphaWriteFCMov   : SchedWrite;
def AlphaWriteFBr     : SchedWrite;
def AlphaWriteFDivS   : SchedWrite;
def AlphaWriteFDivT   : SchedWrite;
def AlphaWriteFSqrtS  : SchedWrite;
def AlphaWriteFSqrtT  : SchedWrite;
def AlphaWriteFToI    : SchedWrite;
def AlphaWriteIToF    : SchedWrite;
def AlphaWriteNop     : SchedWrite;
def AlphaWriteBarrier : SchedWrite;
def AlphaWriteTrapB   : SchedWrite;
def AlphaWriteMemMisc : SchedWrite;
def AlphaWriteFPCR    : SchedWrite;

// Abstract SchedRead classes for per-microarchitecture ReadAdvance bypasses
// and cross-domain stalls.
def AlphaReadBaseAddr   : SchedRead;
def AlphaReadIStoreData : SchedRead;
def AlphaReadFStoreData : SchedRead;
def AlphaReadIBrCond    : SchedRead;

// SchedWrite aliases attached to Alpha instruction definitions.
def s_ild     : WriteSequence<[AlphaWriteILoad]>;
def s_fld     : WriteSequence<[AlphaWriteFLoad]>;
def s_ist     : WriteSequence<[AlphaWriteIStore]>;
def s_fst     : WriteSequence<[AlphaWriteFStore]>;
def s_lda     : WriteSequence<[AlphaWriteIAdd]>;
def s_rpcc    : WriteSequence<[AlphaWriteRPCC]>;
def s_icbr    : WriteSequence<[AlphaWriteIBr]>;
def s_ubr     : WriteSequence<[AlphaWriteUBr]>;
def s_jsr     : WriteSequence<[AlphaWriteJsr]>;
def s_iadd    : WriteSequence<[AlphaWriteIAdd]>;
def s_ilog    : WriteSequence<[AlphaWriteILog]>;
def s_icomp   : WriteSequence<[AlphaWriteICmp]>;
def s_ishf    : WriteSequence<[AlphaWriteIShf]>;
def s_isext   : WriteSequence<[AlphaWriteISext]>;
def s_cmov    : WriteSequence<[AlphaWriteCMov]>;
def s_imull   : WriteSequence<[AlphaWriteIMulL]>;
def s_imulq   : WriteSequence<[AlphaWriteIMulQ]>;
def s_imulh   : WriteSequence<[AlphaWriteIMulH]>;
def s_imisc   : WriteSequence<[AlphaWriteIMisc]>;
def s_fbr     : WriteSequence<[AlphaWriteFBr]>;
def s_fadd    : WriteSequence<[AlphaWriteFAdd]>;
def s_fmul    : WriteSequence<[AlphaWriteFMul]>;
def s_fcpys   : WriteSequence<[AlphaWriteFCpys]>;
def s_fcmov   : WriteSequence<[AlphaWriteFCMov]>;
def s_fdivt   : WriteSequence<[AlphaWriteFDivT]>;
def s_fdivs   : WriteSequence<[AlphaWriteFDivS]>;
def s_fsqrts  : WriteSequence<[AlphaWriteFSqrtS]>;
def s_fsqrtt  : WriteSequence<[AlphaWriteFSqrtT]>;
def s_ftoi    : WriteSequence<[AlphaWriteFToI]>;
def s_itof    : WriteSequence<[AlphaWriteIToF]>;
def s_nop      : WriteSequence<[AlphaWriteNop]>;
def s_barrier  : WriteSequence<[AlphaWriteBarrier]>;
def s_trapb    : WriteSequence<[AlphaWriteTrapB]>;
def s_mem_misc : WriteSequence<[AlphaWriteMemMisc]>;
def s_fpcr     : WriteSequence<[AlphaWriteFPCR]>;
def s_pseudo   : SchedWrite;

//===----------------------------------------------------------------------===//
// 1. Alpha 21064 (EV4) and 21064A (EV45) — 2-wide in-order
//===----------------------------------------------------------------------===//

// 21064 (EV4): 8KB I-cache, 8KB D-cache.
def Alpha21064Model : SchedMachineModel {
  let IssueWidth = 2;
  let MicroOpBufferSize = 0; // In-order
  let LoadLatency = 3;
  let MispredictPenalty = 4;
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

// 21064A (EV45): 16KB I-cache, 16KB D-cache; faster FP divider, unchanged IMUL.
def Alpha21064AModel : SchedMachineModel {
  let IssueWidth = 2;
  let MicroOpBufferSize = 0; // In-order
  let LoadLatency = 3;
  let MispredictPenalty = 4;
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

multiclass AlphaEV4WriteRes<SchedMachineModel Model,
                            ProcResourceKind IB0, ProcResourceKind IB1,
                            ProcResourceKind Abox, ProcResourceKind Bbox,
                            ProcResourceKind Mul, ProcResourceKind FDiv,
                            int FDivSLat, int FDivSRel,
                            int FDivTLat, int FDivTRel> {
  let SchedModel = Model in {
    def : WriteRes<AlphaWriteILoad,  [Abox]>       { let Latency = 3; }
    def : WriteRes<AlphaWriteFLoad,  [Abox]>       { let Latency = 3; }
    def : WriteRes<AlphaWriteIStore, [IB1, Abox]>  { let Latency = 0; }
    def : WriteRes<AlphaWriteFStore, [IB0, Abox]>  { let Latency = 0; }
    def : WriteRes<AlphaWriteIAdd,   [IB0]>        { let Latency = 1; }
    def : WriteRes<AlphaWriteILog,   [IB0]>        { let Latency = 1; }
    def : WriteRes<AlphaWriteICmp,   [IB0]>        { let Latency = 2; }
    def : WriteRes<AlphaWriteIShf,   [IB0]>        { let Latency = 2; }
    def : WriteRes<AlphaWriteISext,  [IB0]>        { let Latency = 2; }
    def : WriteRes<AlphaWriteCMov,   [IB0]>        { let Latency = 2; }
    def : WriteRes<AlphaWriteIMulL,  [IB0, Mul]> {
      let Latency = 21;
      let ReleaseAtCycles = [1, 19];
    }
    def : WriteRes<AlphaWriteIMulQ,  [IB0, Mul]> {
      let Latency = 23;
      let ReleaseAtCycles = [1, 21];
    }
    def : WriteRes<AlphaWriteIMulH,  [IB0, Mul]> {
      let Latency = 23;
      let ReleaseAtCycles = [1, 21];
    }
    def : WriteRes<AlphaWriteIMisc,  [IB0]>        { let Latency = 2; }
    def : WriteRes<AlphaWriteIBr,     [IB1, Bbox]>       { let Latency = 1; }
    // DEC 21064 HRM Fig. 2-8: UBR/JSR link register latency is 3 cycles.
    def : WriteRes<AlphaWriteUBr,     [IB1, Abox, Bbox]> { let Latency = 3; }
    def : WriteRes<AlphaWriteJsr,     [IB1, Abox, Bbox]> { let Latency = 3; }
    def : WriteRes<AlphaWriteRPCC,    [IB1, Abox]>       { let Latency = 3; }
    def : WriteRes<AlphaWriteFAdd,   [IB1]>        { let Latency = 6; }
    def : WriteRes<AlphaWriteFMul,   [IB1]>        { let Latency = 6; }
    def : WriteRes<AlphaWriteFCpys,  [IB1]>        { let Latency = 6; }
    def : WriteRes<AlphaWriteFCMov,  [IB1]>        { let Latency = 6; }
    def : WriteRes<AlphaWriteFBr,    [IB0, Bbox]>  { let Latency = 1; }
    def : WriteRes<AlphaWriteFDivS,  [IB1, FDiv]> {
      let Latency = FDivSLat;
      let ReleaseAtCycles = [1, FDivSRel];
    }
    def : WriteRes<AlphaWriteFDivT,  [IB1, FDiv]> {
      let Latency = FDivTLat;
      let ReleaseAtCycles = [1, FDivTRel];
    }
    // Unsupported FIX ops on EV4 still need a complete-model mapping.
    def : WriteRes<AlphaWriteFSqrtS, [IB1, FDiv]> {
      let Latency = FDivSLat;
      let ReleaseAtCycles = [1, FDivSRel];
    }
    def : WriteRes<AlphaWriteFSqrtT, [IB1, FDiv]> {
      let Latency = FDivTLat;
      let ReleaseAtCycles = [1, FDivTRel];
    }
    def : WriteRes<AlphaWriteFToI,   [Abox]>       { let Latency = 6; }
    def : WriteRes<AlphaWriteIToF,   [Abox]>       { let Latency = 6; }
    def : WriteRes<AlphaWriteNop,     []>           { let Latency = 0; let NumMicroOps = 0; }
    def : InstRW<[AlphaWriteIAdd], (instrs COPY)>;
    def : WriteRes<AlphaWriteBarrier, [IB1, Abox]>  { let Latency = 1; }
    def : WriteRes<AlphaWriteTrapB,   [IB1, Abox]>  { let Latency = 1; }
    def : WriteRes<AlphaWriteMemMisc, [IB1, Abox]>  { let Latency = 1; }
    def : WriteRes<AlphaWriteFPCR,    [IB1]>        { let Latency = 6; }

    // 2-cycle ALU -> LD/ST base address & JSR target (21064 HRM Table 2-4).
    def : ReadAdvance<AlphaReadBaseAddr, -1, [AlphaWriteIAdd, AlphaWriteILog]>;
    // 0-cycle dual-issue bypass for IADDLOG/ICMP -> IST; 20/22 for IMUL -> IST.
    def : ReadAdvance<AlphaReadIStoreData, 1,
                      [AlphaWriteIAdd, AlphaWriteILog, AlphaWriteIMulL,
                       AlphaWriteIMulQ, AlphaWriteIMulH, AlphaWriteICmp],
                      [0, 0, 0, 0, 0, 1]>;
    // 4-cycle FPOP -> FST; 32/61 FDIV -> FST on 21064 (17/27 on 21064A).
    def : ReadAdvance<AlphaReadFStoreData, 2,
                      [AlphaWriteFAdd, AlphaWriteFMul, AlphaWriteFCpys,
                       AlphaWriteFCMov, AlphaWriteFDivS, AlphaWriteFDivT]>;
    // 1-cycle ICMP -> IBR bypass (21064 HRM Table 2-4).
    def : ReadAdvance<AlphaReadIBrCond, 1, [AlphaWriteICmp]>;
  }
}

let SchedModel = Alpha21064Model in {
  def EV4IB0  : ProcResource<1> { let BufferSize = 0; }
  def EV4IB1  : ProcResource<1> { let BufferSize = 0; }
  def EV4Abox : ProcResource<1> { let BufferSize = 0; }
  def EV4Bbox : ProcResource<1> { let BufferSize = 0; }
  def EV4Mul  : ProcResource<1> { let BufferSize = 0; }
  def EV4FDiv : ProcResource<1> { let BufferSize = 0; }
}
defm EV4 : AlphaEV4WriteRes<Alpha21064Model,
                            EV4IB0, EV4IB1, EV4Abox, EV4Bbox, EV4Mul, EV4FDiv,
                            34, 30, 63, 59>;

let SchedModel = Alpha21064AModel in {
  def EV45IB0  : ProcResource<1> { let BufferSize = 0; }
  def EV45IB1  : ProcResource<1> { let BufferSize = 0; }
  def EV45Abox : ProcResource<1> { let BufferSize = 0; }
  def EV45Bbox : ProcResource<1> { let BufferSize = 0; }
  def EV45Mul  : ProcResource<1> { let BufferSize = 0; }
  def EV45FDiv : ProcResource<1> { let BufferSize = 0; }
}
defm EV45 : AlphaEV4WriteRes<Alpha21064AModel,
                             EV45IB0, EV45IB1, EV45Abox, EV45Bbox, EV45Mul, EV45FDiv,
                             19, 15, 29, 25>;

//===----------------------------------------------------------------------===//
// 2. Alpha 21164 (EV5 / EV56 / PCA56) — 4-wide in-order (E0, E1, FA, FM)
//===----------------------------------------------------------------------===//

def Alpha21164Model : SchedMachineModel {
  let IssueWidth = 4;
  let MicroOpBufferSize = 0; // In-order
  let LoadLatency = 2;
  let MispredictPenalty = 5;
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

let SchedModel = Alpha21164Model in {
  def EV5E0   : ProcResource<1> { let BufferSize = 0; }
  def EV5E1   : ProcResource<1> { let BufferSize = 0; }
  def EV5EAny : ProcResGroup<[EV5E0, EV5E1]> { let BufferSize = 0; }
  def EV5FA   : ProcResource<1> { let BufferSize = 0; }
  def EV5FM   : ProcResource<1> { let BufferSize = 0; }
  def EV5FAny : ProcResGroup<[EV5FA, EV5FM]> { let BufferSize = 0; }
  def EV5Mul  : ProcResource<1> { let BufferSize = 0; }
  def EV5FDiv : ProcResource<1> { let BufferSize = 0; }

  def : WriteRes<AlphaWriteILoad,   [EV5EAny]> { let Latency = 2; }
  def : WriteRes<AlphaWriteFLoad,   [EV5EAny]> { let Latency = 2; }
  def : WriteRes<AlphaWriteIStore,  [EV5E0]>   { let Latency = 0; }
  def : WriteRes<AlphaWriteFStore,  [EV5E0]>   { let Latency = 0; }
  def : WriteRes<AlphaWriteIAdd,    [EV5EAny]> { let Latency = 1; }
  def : WriteRes<AlphaWriteILog,    [EV5EAny]> { let Latency = 1; }
  def : WriteRes<AlphaWriteICmp,    [EV5EAny]> { let Latency = 1; }
  def : WriteRes<AlphaWriteIShf,    [EV5E0]>   { let Latency = 1; }
  def : WriteRes<AlphaWriteISext,   [EV5E0]>   { let Latency = 1; }
  def : WriteRes<AlphaWriteCMov,    [EV5EAny]> { let Latency = 2; }
  def : WriteRes<AlphaWriteIMulL,   [EV5E0, EV5Mul]> {
    let Latency = 8;
    let ReleaseAtCycles = [1, 4];
  }
  def : WriteRes<AlphaWriteIMulQ,   [EV5E0, EV5Mul]> {
    let Latency = 12;
    let ReleaseAtCycles = [1, 8];
  }
  def : WriteRes<AlphaWriteIMulH,   [EV5E0, EV5Mul]> {
    let Latency = 14;
    let ReleaseAtCycles = [1, 8];
  }
  def : WriteRes<AlphaWriteIMisc,   [EV5E0]>   { let Latency = 1; }
  def : WriteRes<AlphaWriteIBr,     [EV5E1]>   { let Latency = 1; }
  def : WriteRes<AlphaWriteUBr,     [EV5E1]>   { let Latency = 1; }
  def : WriteRes<AlphaWriteJsr,     [EV5E1]>   { let Latency = 1; }
  def : WriteRes<AlphaWriteRPCC,    [EV5E0]>   { let Latency = 2; }
  def : WriteRes<AlphaWriteFAdd,    [EV5FA]>   { let Latency = 4; }
  def : WriteRes<AlphaWriteFMul,    [EV5FM]>   { let Latency = 4; }
  def : WriteRes<AlphaWriteFCpys,   [EV5FAny]> { let Latency = 4; }
  def : WriteRes<AlphaWriteFCMov,   [EV5FA]>   { let Latency = 4; }
  def : WriteRes<AlphaWriteFBr,     [EV5FA]>   { let Latency = 1; }
  // 21164 HRM Table 2-9: FDIVS min 15, typical 19 (range 15-31);
  // FDIVT min 22, typical 31 (range 22-60).
  def : WriteRes<AlphaWriteFDivS,   [EV5FA, EV5FDiv]> {
    let Latency = 19;
    let ReleaseAtCycles = [1, 15];
  }
  def : WriteRes<AlphaWriteFDivT,   [EV5FA, EV5FDiv]> {
    let Latency = 31;
    let ReleaseAtCycles = [1, 22];
  }
  def : WriteRes<AlphaWriteFSqrtS,  [EV5FA, EV5FDiv]> {
    let Latency = 19;
    let ReleaseAtCycles = [1, 15];
  }
  def : WriteRes<AlphaWriteFSqrtT,  [EV5FA, EV5FDiv]> {
    let Latency = 31;
    let ReleaseAtCycles = [1, 22];
  }
  def : WriteRes<AlphaWriteFToI,    [EV5E0]>   { let Latency = 4; }
  def : WriteRes<AlphaWriteIToF,    [EV5E0]>   { let Latency = 4; }
  def : WriteRes<AlphaWriteNop,     []>        { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[AlphaWriteIAdd], (instrs COPY)>;
  def : WriteRes<AlphaWriteBarrier, [EV5E0]>   { let Latency = 1; }
  def : WriteRes<AlphaWriteTrapB,   [EV5E0]>   { let Latency = 1; }
  def : WriteRes<AlphaWriteMemMisc, [EV5E0]>   { let Latency = 1; }
  def : WriteRes<AlphaWriteFPCR,    [EV5FM]>   { let Latency = 4; }

  def : ReadAdvance<AlphaReadBaseAddr, 0>;
  // 0-cycle bypass from E1 ALU to E0 store data (21164 HRM).
  def : ReadAdvance<AlphaReadIStoreData, 1,
                    [AlphaWriteIAdd, AlphaWriteILog, AlphaWriteICmp]>;
  def : ReadAdvance<AlphaReadFStoreData, 0>;
  // 0-cycle bypass from E0/E1 logical/compare to same-cycle E1 IBR (21164 HRM).
  def : ReadAdvance<AlphaReadIBrCond, 1, [AlphaWriteILog, AlphaWriteICmp]>;
}

//===----------------------------------------------------------------------===//
// 3. Alpha 21264 (EV6/EV67/EV68) and 21364 (EV7) — 4-wide OoO
//===----------------------------------------------------------------------===//

def Alpha21264Model : SchedMachineModel {
  let IssueWidth = 4;
  let MicroOpBufferSize = 80;
  let LoopMicroOpBufferSize = 80;
  let LoadLatency = 3;
  let MispredictPenalty = 7;
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

// 21364 (EV7): EV68 core with 16-entry MAF, 32-entry victim buffer, and
// 1.75 MB 7-way on-die L2 cache (12-cycle hit latency).
def Alpha21364Model : SchedMachineModel {
  let IssueWidth = 4;
  let MicroOpBufferSize = 80;
  let LoopMicroOpBufferSize = 80;
  let LoadLatency = 3;
  let HighLatency = 12;
  let MispredictPenalty = 7;
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

multiclass AlphaEV6WriteRes<SchedMachineModel Model,
                            ProcResourceKind L0, ProcResourceKind L1,
                            ProcResourceKind U0, ProcResourceKind U1,
                            ProcResourceKind Lower, ProcResourceKind Upper,
                            ProcResourceKind IntAny, ProcResourceKind FST,
                            ProcResourceKind FA, ProcResourceKind FM,
                            ProcResourceKind FDiv> {
  let SchedModel = Model in {
    def : WriteRes<AlphaWriteILoad,   [Lower]>       { let Latency = 3; }
    def : WriteRes<AlphaWriteFLoad,   [Lower]>       { let Latency = 4; }
    def : WriteRes<AlphaWriteIStore,  [Lower]>       { let Latency = 0; }
    def : WriteRes<AlphaWriteFStore,  [Lower, FST]>  { let Latency = 0; }
    def : WriteRes<AlphaWriteIAdd,    [IntAny]>      { let Latency = 1; }
    def : WriteRes<AlphaWriteILog,    [IntAny]>      { let Latency = 1; }
    def : WriteRes<AlphaWriteICmp,    [IntAny]>      { let Latency = 1; }
    def : WriteRes<AlphaWriteIShf,    [Upper]>       { let Latency = 1; }
    def : WriteRes<AlphaWriteISext,   [Upper]>       { let Latency = 1; }
    // EV6 cracks cmov into cmov1 + cmov2 (2 uops, 2-cycle latency).
    def : WriteRes<AlphaWriteCMov,    [IntAny]> {
      let Latency = 2;
      let ReleaseAtCycles = [2];
      let NumMicroOps = 2;
    }
    // EV6 multiplier on U1 is fully pipelined (1/cycle, 7-cycle latency).
    def : WriteRes<AlphaWriteIMulL,   [U1]>          { let Latency = 7; }
    def : WriteRes<AlphaWriteIMulQ,   [U1]>          { let Latency = 7; }
    def : WriteRes<AlphaWriteIMulH,   [U1]>          { let Latency = 7; }
    // CIX and MVI execute exclusively on U0 with 3-cycle latency.
    def : WriteRes<AlphaWriteIMisc,   [U0]>          { let Latency = 3; }
    def : WriteRes<AlphaWriteIBr,     [Upper]>       { let Latency = 0; }
    // Compaq 21264 CWG Table 2-2: br/bsr/jmp/jsr/ret all execute on L0.
    def : WriteRes<AlphaWriteUBr,     [L0]>          { let Latency = 3; }
    def : WriteRes<AlphaWriteJsr,     [L0]>          { let Latency = 3; }
    def : WriteRes<AlphaWriteRPCC,    [L1]>          { let Latency = 1; }
    def : WriteRes<AlphaWriteFAdd,    [FA]>          { let Latency = 4; }
    def : WriteRes<AlphaWriteFMul,    [FM]>          { let Latency = 4; }
    def : WriteRes<AlphaWriteFCpys,   [FA]>          { let Latency = 4; }
    // EV6 cracks fcmov into fcmov1 + fcmov2 (2 uops, 8-cycle latency).
    def : WriteRes<AlphaWriteFCMov,   [FA]> {
      let Latency = 8;
      let ReleaseAtCycles = [2];
      let NumMicroOps = 2;
    }
    def : WriteRes<AlphaWriteFBr,     [FA]>          { let Latency = 4; }
    def : WriteRes<AlphaWriteFDivS,   [FA, FDiv]> {
      let Latency = 12;
      let ReleaseAtCycles = [1, 9];
    }
    def : WriteRes<AlphaWriteFDivT,   [FA, FDiv]> {
      let Latency = 15;
      let ReleaseAtCycles = [1, 12];
    }
    def : WriteRes<AlphaWriteFSqrtS,  [FA, FDiv]> {
      let Latency = 18;
      let ReleaseAtCycles = [1, 15];
    }
    def : WriteRes<AlphaWriteFSqrtT,  [FA, FDiv]> {
      let Latency = 33;
      let ReleaseAtCycles = [1, 30];
    }
    def : WriteRes<AlphaWriteFToI,    [Lower, FST]>  { let Latency = 3; }
    def : WriteRes<AlphaWriteIToF,    [Lower]>       { let Latency = 4; }
    // UNOP/TRAPB/EXCB are retired in the EV6 mapper with zero issue cost.
    def : WriteRes<AlphaWriteNop,     []>            { let Latency = 0; let NumMicroOps = 0; }
    def : WriteRes<AlphaWriteTrapB,   []>            { let Latency = 0; let NumMicroOps = 0; }
    def : InstRW<[AlphaWriteIAdd], (instrs COPY)>;
    def : WriteRes<AlphaWriteBarrier, [Lower]>       { let Latency = 1; }
    // Compaq 21264 CWG Table 2-2: wh64/wh64en/ecb/wmb/fetch execute on L1 only.
    def : WriteRes<AlphaWriteMemMisc, [L1]>          { let Latency = 0; }
    def : WriteRes<AlphaWriteFPCR,    [FM]>          { let Latency = 4; }

    def : ReadAdvance<AlphaReadBaseAddr, 0>;
    def : ReadAdvance<AlphaReadIStoreData, 0>;
    // Compaq 21264 CWG Table 2-4: 6-cycle fadd/fmul/fcpys -> fst/ftoi (10 for fcmov).
    def : ReadAdvance<AlphaReadFStoreData, -2,
                      [AlphaWriteFAdd, AlphaWriteFMul, AlphaWriteFCpys,
                       AlphaWriteFCMov]>;
    def : ReadAdvance<AlphaReadIBrCond, 0>;
  }
}

let SchedModel = Alpha21264Model in {
  def EV6L0     : ProcResource<1>;
  def EV6L1     : ProcResource<1>;
  def EV6U0     : ProcResource<1>;
  def EV6U1     : ProcResource<1>;
  def EV6Lower  : ProcResGroup<[EV6L0, EV6L1]>;
  def EV6Upper  : ProcResGroup<[EV6U0, EV6U1]>;
  def EV6IntAny : ProcResGroup<[EV6L0, EV6L1, EV6U0, EV6U1]>;
  def EV6FST    : ProcResource<2>;
  def EV6FA     : ProcResource<1>;
  def EV6FM     : ProcResource<1>;
  def EV6FDiv   : ProcResource<1> { let BufferSize = 0; }
}
defm EV6 : AlphaEV6WriteRes<Alpha21264Model,
                            EV6L0, EV6L1, EV6U0, EV6U1,
                            EV6Lower, EV6Upper, EV6IntAny,
                            EV6FST, EV6FA, EV6FM, EV6FDiv>;

let SchedModel = Alpha21364Model in {
  def EV7L0     : ProcResource<1>;
  def EV7L1     : ProcResource<1>;
  def EV7U0     : ProcResource<1>;
  def EV7U1     : ProcResource<1>;
  def EV7Lower  : ProcResGroup<[EV7L0, EV7L1]>;
  def EV7Upper  : ProcResGroup<[EV7U0, EV7U1]>;
  def EV7IntAny : ProcResGroup<[EV7L0, EV7L1, EV7U0, EV7U1]>;
  def EV7FST    : ProcResource<2>;
  def EV7FA     : ProcResource<1>;
  def EV7FM     : ProcResource<1>;
  def EV7FDiv   : ProcResource<1> { let BufferSize = 0; }
}
defm EV7 : AlphaEV6WriteRes<Alpha21364Model,
                            EV7L0, EV7L1, EV7U0, EV7U1,
                            EV7Lower, EV7Upper, EV7IntAny,
                            EV7FST, EV7FA, EV7FM, EV7FDiv>;

//===----------------------------------------------------------------------===//
// 4. Alpha 21464 (EV8) — 8-wide OoO superscalar (256-entry ROB)
//===----------------------------------------------------------------------===//

def Alpha21464Model : SchedMachineModel {
  let IssueWidth = 8;
  let MicroOpBufferSize = 256;
  let LoopMicroOpBufferSize = 128;
  let LoadLatency = 3;
  let MispredictPenalty = 11;
  let PostRAScheduler = 1;
  let CompleteModel = 1;
}

let SchedModel = Alpha21464Model in {
  def EV8Lower  : ProcResource<4>;
  def EV8Upper  : ProcResource<4>;
  def EV8IntAny : ProcResGroup<[EV8Lower, EV8Upper]>;
  def EV8Mul    : ProcResource<2> { let Super = EV8Upper; }
  def EV8IMisc  : ProcResource<2> { let Super = EV8Upper; }
  def EV8FST    : ProcResource<4>;
  def EV8FA     : ProcResource<2>;
  def EV8FM     : ProcResource<2>;
  def EV8FDiv   : ProcResource<2> { let BufferSize = 0; }

  def : WriteRes<AlphaWriteILoad,   [EV8Lower]>  { let Latency = 3; }
  def : WriteRes<AlphaWriteFLoad,   [EV8Lower]>  { let Latency = 4; }
  def : WriteRes<AlphaWriteIStore,  [EV8Lower]>  { let Latency = 0; }
  def : WriteRes<AlphaWriteFStore,  [EV8Lower, EV8FST]> { let Latency = 0; }
  def : WriteRes<AlphaWriteIAdd,    [EV8IntAny]> { let Latency = 1; }
  def : WriteRes<AlphaWriteILog,    [EV8IntAny]> { let Latency = 1; }
  def : WriteRes<AlphaWriteICmp,    [EV8IntAny]> { let Latency = 1; }
  def : WriteRes<AlphaWriteIShf,    [EV8Upper]>  { let Latency = 1; }
  def : WriteRes<AlphaWriteISext,   [EV8Upper]>  { let Latency = 1; }
  def : WriteRes<AlphaWriteCMov,    [EV8IntAny]> {
    let Latency = 2;
    let ReleaseAtCycles = [2];
    let NumMicroOps = 2;
  }
  def : WriteRes<AlphaWriteIMulL,   [EV8Mul]>    { let Latency = 7; }
  def : WriteRes<AlphaWriteIMulQ,   [EV8Mul]>    { let Latency = 7; }
  def : WriteRes<AlphaWriteIMulH,   [EV8Mul]>    { let Latency = 7; }
  def : WriteRes<AlphaWriteIMisc,   [EV8IMisc]>  { let Latency = 3; }
  def : WriteRes<AlphaWriteIBr,     [EV8Upper]>  { let Latency = 0; }
  def : WriteRes<AlphaWriteUBr,     [EV8Lower]>  { let Latency = 3; }
  def : WriteRes<AlphaWriteJsr,     [EV8Lower]>  { let Latency = 3; }
  def : WriteRes<AlphaWriteRPCC,    [EV8Lower]>  { let Latency = 1; }
  def : WriteRes<AlphaWriteFAdd,    [EV8FA]>     { let Latency = 4; }
  def : WriteRes<AlphaWriteFMul,    [EV8FM]>     { let Latency = 4; }
  def : WriteRes<AlphaWriteFCpys,   [EV8FA]>     { let Latency = 4; }
  def : WriteRes<AlphaWriteFCMov,   [EV8FA]> {
    let Latency = 8;
    let ReleaseAtCycles = [2];
    let NumMicroOps = 2;
  }
  def : WriteRes<AlphaWriteFBr,     [EV8FA]>     { let Latency = 4; }
  def : WriteRes<AlphaWriteFDivS,   [EV8FA, EV8FDiv]> {
    let Latency = 12;
    let ReleaseAtCycles = [1, 9];
  }
  def : WriteRes<AlphaWriteFDivT,   [EV8FA, EV8FDiv]> {
    let Latency = 15;
    let ReleaseAtCycles = [1, 12];
  }
  def : WriteRes<AlphaWriteFSqrtS,  [EV8FA, EV8FDiv]> {
    let Latency = 18;
    let ReleaseAtCycles = [1, 15];
  }
  def : WriteRes<AlphaWriteFSqrtT,  [EV8FA, EV8FDiv]> {
    let Latency = 33;
    let ReleaseAtCycles = [1, 30];
  }
  def : WriteRes<AlphaWriteFToI,    [EV8Lower, EV8FST]> { let Latency = 3; }
  def : WriteRes<AlphaWriteIToF,    [EV8Lower]>  { let Latency = 4; }
  def : WriteRes<AlphaWriteNop,     []>          { let Latency = 0; let NumMicroOps = 0; }
  def : WriteRes<AlphaWriteTrapB,   []>          { let Latency = 0; let NumMicroOps = 0; }
  def : InstRW<[AlphaWriteIAdd], (instrs COPY)>;
  def : WriteRes<AlphaWriteBarrier, [EV8Lower]>  { let Latency = 1; }
  def : WriteRes<AlphaWriteMemMisc, [EV8Lower]>  { let Latency = 0; }
  def : WriteRes<AlphaWriteFPCR,    [EV8FM]>     { let Latency = 4; }

  def : ReadAdvance<AlphaReadBaseAddr, 0>;
  def : ReadAdvance<AlphaReadIStoreData, 0>;
  def : ReadAdvance<AlphaReadFStoreData, -2,
                    [AlphaWriteFAdd, AlphaWriteFMul, AlphaWriteFCpys,
                     AlphaWriteFCMov]>;
  def : ReadAdvance<AlphaReadIBrCond, 0>;
}

