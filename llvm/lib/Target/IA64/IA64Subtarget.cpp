//===-- IA64Subtarget.cpp - IA-64 Subtarget Information -------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements the IA-64 (Intel Itanium) specific subclass of
// TargetSubtargetInfo.
//
//===----------------------------------------------------------------------===//

#include "IA64Subtarget.h"
#include "IA64.h"
#include "IA64TargetMachine.h"
#include "llvm/CodeGen/LibcallLoweringInfo.h"
#include "llvm/CodeGen/MachinePipeliner.h"
#include "llvm/CodeGen/MachineScheduler.h"

#define DEBUG_TYPE "ia64-subtarget"

#define GET_SUBTARGETINFO_TARGET_DESC
#define GET_SUBTARGETINFO_CTOR
#include "IA64GenSubtargetInfo.inc"

using namespace llvm;

#include "IA64GenDFAPacketizer.inc"

IA64Subtarget::IA64Subtarget(const Triple &TT, StringRef CPU, StringRef TuneCPU,
                             StringRef FS, const IA64TargetMachine &TM)
    : IA64GenSubtargetInfo(TT, CPU.empty() ? "generic" : CPU,
                           TuneCPU.empty() ? (CPU.empty() ? "generic" : CPU)
                                           : TuneCPU,
                           FS),
      InstrInfo(initializeSubtargetDependencies(CPU, TuneCPU, FS)),
      FrameLowering(*this), TLInfo(TM, *this), TSInfo() {}

IA64Subtarget &
IA64Subtarget::initializeSubtargetDependencies(StringRef CPU, StringRef TuneCPU,
                                               StringRef FS) {
  std::string CPUName = CPU.empty() ? std::string("generic") : std::string(CPU);
  std::string TuneName = TuneCPU.empty() ? CPUName : std::string(TuneCPU);
  ParseSubtargetFeatures(CPUName, TuneName, FS);
  InstrItins = getInstrItineraryForCPU(TuneName);
  return *this;
}

bool IA64Subtarget::enableMachinePipeliner() const {
  return isIA64PipelinerEnabled();
}

void IA64Subtarget::overrideSchedPolicy(MachineSchedPolicy &Policy,
                                        const SchedRegion & /*Region*/) const {
  // Bidirectional latency-driven scheduling maximizes 6-wide / 12-wide EPIC
  // instruction-group ILP across IA-64's large 128-GR / 128-FR register files.
  Policy.OnlyTopDown = false;
  Policy.OnlyBottomUp = false;
  Policy.DisableLatencyHeuristic = false;
}

void IA64Subtarget::overridePipelinerPolicy(
    MachinePipelinerPolicy &Policy) const {
  // IA-64 hardware rotating registers (br.ctop / br.wtop) execute up to 16
  // overlapped stages in a single compact kernel with zero prolog/epilog
  // code-size expansion (crucial for 6-cycle FP loads + 4-cycle FMACs).
  Policy.MaxStages = 15;
  // Retry larger IIs if a tight II exceeds the rotating GR budget or stage
  // span constraints in IA64PipelinerLoopInfo::shouldUseSchedule().
  Policy.RetryOnTargetReject = true;
}

void IA64Subtarget::initLibcallLoweringInfo(LibcallLoweringInfo &Info) const {
  Info.setLibcallImpl(RTLIB::MEMCPY, RTLIB::impl_memcpy);
  Info.setLibcallImpl(RTLIB::MEMMOVE, RTLIB::impl_memmove);
  Info.setLibcallImpl(RTLIB::MEMSET, RTLIB::impl_memset);

  if (getTargetTriple().isWindowsMSVCEnvironment()) {
    Info.setLibcallImpl(RTLIB::STACK_CHECK_GUARD,
                        RTLIB::impl___security_cookie);
    Info.setLibcallImpl(RTLIB::SECURITY_CHECK_COOKIE,
                        RTLIB::impl___security_check_cookie);
  } else {
    Info.setLibcallImpl(RTLIB::STACK_CHECK_GUARD,
                        RTLIB::impl___stack_chk_guard);
    Info.setLibcallImpl(RTLIB::STACKPROTECTOR_CHECK_FAIL,
                        RTLIB::impl___stack_chk_fail);
  }
}
