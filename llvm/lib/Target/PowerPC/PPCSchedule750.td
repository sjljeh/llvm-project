//===-- PPCSchedule750.td - PPC 750 Scheduling Definitions -*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file defines the scheduling model and itinerary class data for the
// PowerPC 750 / G3 superscalar processor (2-wide dispatch + BPU, 2 integer
// units, 1 LSU, 1 FPU, 1 SRU, 6-entry completion queue, no AltiVec).
//
//===----------------------------------------------------------------------===//

def P750_BPU  : FuncUnit; // Branch processing unit
def P750_LSU  : FuncUnit; // Load/store unit
def P750_SRU  : FuncUnit; // System register unit
def P750_IU1  : FuncUnit; // Integer unit 1 (all integer ops, incl. mul/div)
def P750_IU2  : FuncUnit; // Integer unit 2 (single-cycle integer ops)
def P750_FPU  : FuncUnit; // Pipelined floating-point unit

def PPC750Itineraries : ProcessorItineraries<
  [P750_IU1, P750_IU2, P750_FPU, P750_BPU, P750_SRU, P750_LSU], [], [
  InstrItinData<IIC_IntSimple   , [InstrStage<1, [P750_IU1, P750_IU2]>]>,
  InstrItinData<IIC_IntGeneral  , [InstrStage<1, [P750_IU1, P750_IU2]>]>,
  InstrItinData<IIC_IntCompare  , [InstrStage<1, [P750_IU1, P750_IU2]>]>,
  InstrItinData<IIC_IntDivW     , [InstrStage<19, [P750_IU1]>]>,
  InstrItinData<IIC_IntMFFS     , [InstrStage<3, [P750_FPU]>]>,
  InstrItinData<IIC_IntMTFSB0   , [InstrStage<3, [P750_FPU]>]>,
  InstrItinData<IIC_IntMulHW    , [InstrStage<5, [P750_IU1]>]>,
  InstrItinData<IIC_IntMulHWU   , [InstrStage<6, [P750_IU1]>]>,
  InstrItinData<IIC_IntMulLI    , [InstrStage<3, [P750_IU1]>]>,
  InstrItinData<IIC_IntRotate   , [InstrStage<1, [P750_IU1, P750_IU2]>]>,
  InstrItinData<IIC_IntShift    , [InstrStage<1, [P750_IU1, P750_IU2]>]>,
  InstrItinData<IIC_IntTrapW    , [InstrStage<2, [P750_IU1, P750_IU2]>]>,
  InstrItinData<IIC_BrB         , [InstrStage<1, [P750_BPU]>]>,
  InstrItinData<IIC_BrCR        , [InstrStage<1, [P750_SRU]>]>,
  InstrItinData<IIC_BrMCR       , [InstrStage<1, [P750_SRU]>]>,
  InstrItinData<IIC_BrMCRX      , [InstrStage<1, [P750_SRU]>]>,
  InstrItinData<IIC_LdStDCBF    , [InstrStage<3, [P750_LSU]>]>,
  InstrItinData<IIC_LdStDCBI    , [InstrStage<3, [P750_LSU]>]>,
  InstrItinData<IIC_LdStLoad    , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStLoadUpd , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStLoadUpdX, [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStStore   , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStSTU     , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStSTUX    , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStICBI    , [InstrStage<3, [P750_LSU]>]>,
  InstrItinData<IIC_LdStSTFD    , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStSTFDU   , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStLFD     , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStLFDU    , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStLFDUX   , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStLHA     , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStLHAU    , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStLHAUX   , [InstrStage<2, [P750_LSU]>]>,
  InstrItinData<IIC_LdStLMW     , [InstrStage<34, [P750_LSU]>]>,
  InstrItinData<IIC_LdStLWARX   , [InstrStage<3, [P750_LSU]>]>,
  InstrItinData<IIC_LdStSTWCX   , [InstrStage<8, [P750_LSU]>]>,
  InstrItinData<IIC_LdStSync    , [InstrStage<3, [P750_LSU]>]>,
  InstrItinData<IIC_SprISYNC    , [InstrStage<2, [P750_SRU]>]>,
  InstrItinData<IIC_SprMFSR     , [InstrStage<3, [P750_SRU]>]>,
  InstrItinData<IIC_SprMTMSR    , [InstrStage<1, [P750_SRU]>]>,
  InstrItinData<IIC_SprMTSR     , [InstrStage<2, [P750_SRU]>]>,
  InstrItinData<IIC_SprTLBSYNC  , [InstrStage<3, [P750_SRU]>]>,
  InstrItinData<IIC_SprMFCR     , [InstrStage<1, [P750_SRU]>]>,
  InstrItinData<IIC_SprMFMSR    , [InstrStage<1, [P750_SRU]>]>,
  InstrItinData<IIC_SprMFSPR    , [InstrStage<3, [P750_SRU]>]>,
  InstrItinData<IIC_SprMFTB     , [InstrStage<3, [P750_SRU]>]>,
  InstrItinData<IIC_SprMTSPR    , [InstrStage<2, [P750_SRU]>]>,
  InstrItinData<IIC_SprMTSRIN   , [InstrStage<2, [P750_SRU]>]>,
  InstrItinData<IIC_SprRFI      , [InstrStage<2, [P750_SRU]>]>,
  InstrItinData<IIC_SprSC       , [InstrStage<2, [P750_SRU]>]>,
  InstrItinData<IIC_FPGeneral   , [InstrStage<3, [P750_FPU]>]>,
  InstrItinData<IIC_FPAddSub    , [InstrStage<3, [P750_FPU]>]>,
  InstrItinData<IIC_FPCompare   , [InstrStage<3, [P750_FPU]>]>,
  InstrItinData<IIC_FPDivD      , [InstrStage<31, [P750_FPU]>]>,
  InstrItinData<IIC_FPDivS      , [InstrStage<17, [P750_FPU]>]>,
  InstrItinData<IIC_FPFused     , [InstrStage<3, [P750_FPU]>]>,
  InstrItinData<IIC_FPRes       , [InstrStage<3, [P750_FPU]>]>
]>;

def PPC750Model : SchedMachineModel {
  let IssueWidth = 2;       // Up to 2 non-branch instructions dispatched/cycle.
  let MicroOpBufferSize = 6; // 6-entry completion queue.
  let LoadLatency = 2;      // 2-cycle L1 load latency.
  let MispredictPenalty = 5;
  let CompleteModel = 0;
  let Itineraries = PPC750Itineraries;
}
