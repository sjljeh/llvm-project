//===- AlphaSubtarget.cpp - Alpha Subtarget Information ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the Alpha specific subclass of TargetSubtargetInfo.
//
//===----------------------------------------------------------------------===//

#include "AlphaSubtarget.h"
#include "Alpha.h"
#include "AlphaTargetMachine.h"
#include "llvm/CodeGen/LibcallLoweringInfo.h"
#include "llvm/CodeGen/MachineScheduler.h"

#define GET_SUBTARGETINFO_TARGET_DESC
#define DEBUG_TYPE "alpha-subtarget"
#define GET_SUBTARGETINFO_CTOR
#include "AlphaGenSubtargetInfo.inc"

using namespace llvm;

static StringRef getEffectiveAlphaCPU(StringRef CPU) {
  return CPU.empty() ? StringRef("generic") : CPU;
}

static StringRef getEffectiveAlphaTuneCPU(StringRef CPU, StringRef TuneCPU) {
  return TuneCPU.empty() ? getEffectiveAlphaCPU(CPU) : TuneCPU;
}

AlphaSubtarget::AlphaSubtarget(const Triple &TT, StringRef CPU,
                               StringRef TuneCPU, StringRef FS,
                               const AlphaTargetMachine &TM)
    : AlphaGenSubtargetInfo(TT, getEffectiveAlphaCPU(CPU),
                            getEffectiveAlphaTuneCPU(CPU, TuneCPU), FS),
      IsTASO(TM.Options.MCOptions.getABIName() == "taso"),
      InstrInfo(initializeSubtargetDependencies(CPU, TuneCPU, FS)),
      FrameLowering(*this), TLInfo(TM, *this), TSInfo() {}

AlphaSubtarget &
AlphaSubtarget::initializeSubtargetDependencies(StringRef CPU,
                                                StringRef TuneCPU,
                                                StringRef FS) {
  StringRef CPUName = getEffectiveAlphaCPU(CPU);
  StringRef TuneName = getEffectiveAlphaTuneCPU(CPU, TuneCPU);

  ParseSubtargetFeatures(CPUName, TuneName, FS);
  return *this;
}

void AlphaSubtarget::overrideSchedPolicy(MachineSchedPolicy &Policy,
                                         const SchedRegion &Region) const {
  if (!getSchedModel().isOutOfOrder()) {
    // In-order 21064/21164 pipelines benefit from top-down latency scheduling
    // while still tracking register pressure pre-RA.
    Policy.OnlyTopDown = true;
    Policy.OnlyBottomUp = false;
  }
}

void AlphaSubtarget::overridePostRASchedPolicy(
    MachineSchedPolicy &Policy, const SchedRegion &Region) const {
  if (!getSchedModel().isOutOfOrder()) {
    Policy.OnlyTopDown = true;
    Policy.OnlyBottomUp = false;
  }
}

std::optional<unsigned>
AlphaSubtarget::getCacheSize(unsigned Level) const {
  if (Level == 0) {
    // L1D cache size in bytes:
    //   EV6/EV7/EV8: 64 KB; EV45: 16 KB; EV4/EV5: 8 KB.
    if (HasCacheLine64)
      return 64 * 1024;
    if (!HasEV5LASTrap && (getCPU().contains("a") || getCPU() == "ev45"))
      return 16 * 1024;
    return 8 * 1024;
  }
  if (Level == 1) {
    // On-chip L2 cache size in bytes:
    //   EV5/EV56/PCA56: 96 KB Scache; EV7: 1.75 MB; EV8: 2 MB.
    if (HasEV7PrefetchEN)
      return getSchedModel().IssueWidth >= 8 ? 2048 * 1024 : 1792 * 1024;
    if (HasEV5LASTrap)
      return 96 * 1024;
  }
  return std::nullopt;
}

std::optional<unsigned>
AlphaSubtarget::getCacheAssociativity(unsigned Level) const {
  if (Level == 0)
    return HasCacheLine64 ? 2 : 1; // 2-way on EV6+, direct-mapped on EV4/EV5
  if (Level == 1) {
    if (HasEV7PrefetchEN)
      return getSchedModel().IssueWidth >= 8 ? 8 : 7;
    if (HasEV5LASTrap)
      return 3; // 96 KB 3-way set-associative Scache on 21164
  }
  return std::nullopt;
}

void AlphaSubtarget::initLibcallLoweringInfo(
    LibcallLoweringInfo &Info) const {
  Info.setLibcallImpl(RTLIB::MEMCPY, RTLIB::impl_memcpy);
  Info.setLibcallImpl(RTLIB::MEMMOVE, RTLIB::impl_memmove);
  Info.setLibcallImpl(RTLIB::MEMSET, RTLIB::impl_memset);
  // The stack protector: the MSVC CRT's /GS cookie, or the glibc guard.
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
