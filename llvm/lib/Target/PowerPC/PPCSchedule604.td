//===-- PPCSchedule604.td - PPC 604 Scheduling Definitions -*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file defines the scheduling model and itinerary class data for the
// PowerPC 604 / 604e 4-wide out-of-order superscalar processors (2 SCIUs,
// 1 MCIU, 1 LSU, 1 FPU, 1 BPU, 16-entry reorder buffer).
//
//===----------------------------------------------------------------------===//

def P604_BPU   : FuncUnit; // Branch processing unit
def P604_LSU   : FuncUnit; // Load/store unit
def P604_SCIU1 : FuncUnit; // Single-cycle integer unit 1
def P604_SCIU2 : FuncUnit; // Single-cycle integer unit 2
def P604_MCIU  : FuncUnit; // Multiple-cycle integer unit (mul/div/CR/SPR)
def P604_FPU   : FuncUnit; // Pipelined floating-point unit

def PPC604Itineraries : ProcessorItineraries<
  [P604_SCIU1, P604_SCIU2, P604_MCIU, P604_LSU, P604_FPU, P604_BPU], [], [
  InstrItinData<IIC_IntSimple   , [InstrStage<1, [P604_SCIU1, P604_SCIU2]>]>,
  InstrItinData<IIC_IntGeneral  , [InstrStage<1, [P604_SCIU1, P604_SCIU2]>]>,
  InstrItinData<IIC_IntCompare  , [InstrStage<1, [P604_SCIU1, P604_SCIU2]>]>,
  InstrItinData<IIC_IntDivW     , [InstrStage<20, [P604_MCIU]>]>,
  InstrItinData<IIC_IntMFFS     , [InstrStage<3, [P604_FPU]>]>,
  InstrItinData<IIC_IntMTFSB0   , [InstrStage<3, [P604_FPU]>]>,
  InstrItinData<IIC_IntMulHW    , [InstrStage<4, [P604_MCIU]>]>,
  InstrItinData<IIC_IntMulHWU   , [InstrStage<4, [P604_MCIU]>]>,
  InstrItinData<IIC_IntMulLI    , [InstrStage<3, [P604_MCIU]>]>,
  InstrItinData<IIC_IntRotate   , [InstrStage<1, [P604_SCIU1, P604_SCIU2]>]>,
  InstrItinData<IIC_IntShift    , [InstrStage<1, [P604_SCIU1, P604_SCIU2]>]>,
  InstrItinData<IIC_IntTrapW    , [InstrStage<1, [P604_SCIU1, P604_SCIU2]>]>,
  InstrItinData<IIC_BrB         , [InstrStage<1, [P604_BPU]>]>,
  InstrItinData<IIC_BrCR        , [InstrStage<1, [P604_BPU]>]>,
  InstrItinData<IIC_BrMCR       , [InstrStage<1, [P604_BPU]>]>,
  InstrItinData<IIC_BrMCRX      , [InstrStage<1, [P604_MCIU]>]>,
  InstrItinData<IIC_LdStDCBF    , [InstrStage<3, [P604_LSU]>]>,
  InstrItinData<IIC_LdStDCBI    , [InstrStage<3, [P604_LSU]>]>,
  InstrItinData<IIC_LdStLoad    , [InstrStage<2, [P604_LSU]>]>,
  InstrItinData<IIC_LdStLoadUpd , [InstrStage<2, [P604_LSU]>]>,
  InstrItinData<IIC_LdStLoadUpdX, [InstrStage<2, [P604_LSU]>]>,
  InstrItinData<IIC_LdStStore   , [InstrStage<1, [P604_LSU]>]>,
  InstrItinData<IIC_LdStSTU     , [InstrStage<1, [P604_LSU]>]>,
  InstrItinData<IIC_LdStSTUX    , [InstrStage<1, [P604_LSU]>]>,
  InstrItinData<IIC_LdStICBI    , [InstrStage<3, [P604_LSU]>]>,
  InstrItinData<IIC_LdStSTFD    , [InstrStage<1, [P604_LSU]>]>,
  InstrItinData<IIC_LdStSTFDU   , [InstrStage<1, [P604_LSU]>]>,
  InstrItinData<IIC_LdStLFD     , [InstrStage<3, [P604_LSU]>]>,
  InstrItinData<IIC_LdStLFDU    , [InstrStage<3, [P604_LSU]>]>,
  InstrItinData<IIC_LdStLFDUX   , [InstrStage<3, [P604_LSU]>]>,
  InstrItinData<IIC_LdStLHA     , [InstrStage<2, [P604_LSU]>]>,
  InstrItinData<IIC_LdStLHAU    , [InstrStage<2, [P604_LSU]>]>,
  InstrItinData<IIC_LdStLHAUX   , [InstrStage<2, [P604_LSU]>]>,
  InstrItinData<IIC_LdStLMW     , [InstrStage<34, [P604_LSU]>]>,
  InstrItinData<IIC_LdStLWARX   , [InstrStage<3, [P604_LSU]>]>,
  InstrItinData<IIC_LdStSTWCX   , [InstrStage<8, [P604_LSU]>]>,
  InstrItinData<IIC_LdStSync    , [InstrStage<3, [P604_LSU]>]>,
  InstrItinData<IIC_SprISYNC    , [InstrStage<3, [P604_MCIU]>]>,
  InstrItinData<IIC_SprMFSR     , [InstrStage<3, [P604_MCIU]>]>,
  InstrItinData<IIC_SprMTMSR    , [InstrStage<1, [P604_MCIU]>]>,
  InstrItinData<IIC_SprMTSR     , [InstrStage<2, [P604_MCIU]>]>,
  InstrItinData<IIC_SprTLBSYNC  , [InstrStage<3, [P604_LSU]>]>,
  InstrItinData<IIC_SprMFCR     , [InstrStage<3, [P604_MCIU]>]>,
  InstrItinData<IIC_SprMFMSR    , [InstrStage<3, [P604_MCIU]>]>,
  InstrItinData<IIC_SprMFSPR    , [InstrStage<3, [P604_MCIU]>]>,
  InstrItinData<IIC_SprMFTB     , [InstrStage<3, [P604_MCIU]>]>,
  InstrItinData<IIC_SprMTSPR    , [InstrStage<3, [P604_MCIU]>]>,
  InstrItinData<IIC_SprMTSRIN   , [InstrStage<3, [P604_MCIU]>]>,
  InstrItinData<IIC_SprRFI      , [InstrStage<3, [P604_MCIU]>]>,
  InstrItinData<IIC_SprSC       , [InstrStage<3, [P604_MCIU]>]>,
  InstrItinData<IIC_FPGeneral   , [InstrStage<3, [P604_FPU]>]>,
  InstrItinData<IIC_FPAddSub    , [InstrStage<3, [P604_FPU]>]>,
  InstrItinData<IIC_FPCompare   , [InstrStage<3, [P604_FPU]>]>,
  InstrItinData<IIC_FPDivD      , [InstrStage<31, [P604_FPU]>]>,
  InstrItinData<IIC_FPDivS      , [InstrStage<18, [P604_FPU]>]>,
  InstrItinData<IIC_FPFused     , [InstrStage<3, [P604_FPU]>]>,
  InstrItinData<IIC_FPRes       , [InstrStage<3, [P604_FPU]>]>
]>;

def PPC604Model : SchedMachineModel {
  let IssueWidth = 4;        // Up to 4 instructions dispatched per cycle.
  let MicroOpBufferSize = 16; // 16-entry reorder buffer.
  let LoadLatency = 2;       // 2-cycle L1 integer load latency.
  let MispredictPenalty = 6;
  let CompleteModel = 0;
  let Itineraries = PPC604Itineraries;
}
