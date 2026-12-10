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

#define GET_SUBTARGETINFO_TARGET_DESC
#define GET_SUBTARGETINFO_CTOR
#include "AlphaGenSubtargetInfo.inc"

using namespace llvm;

AlphaSubtarget::AlphaSubtarget(const Triple &TT, StringRef CPU,
                               StringRef TuneCPU, StringRef FS,
                               const AlphaTargetMachine &TM)
    : AlphaGenSubtargetInfo(TT, CPU, TuneCPU.empty() ? CPU : TuneCPU, FS),
      IsTASO(TM.Options.MCOptions.getABIName() == "taso"),
      InstrInfo(initializeSubtargetDependencies(CPU, TuneCPU, FS)),
      FrameLowering(*this), TLInfo(TM, *this), TSInfo() {}

AlphaSubtarget &
AlphaSubtarget::initializeSubtargetDependencies(StringRef CPU,
                                                StringRef TuneCPU,
                                                StringRef FS) {
  std::string CPUName = CPU.empty() ? std::string("generic") : std::string(CPU);
  std::string TuneName =
      TuneCPU.empty() ? CPUName : std::string(TuneCPU);

  ParseSubtargetFeatures(CPUName, TuneName, FS);
  return *this;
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
