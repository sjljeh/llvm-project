//===--- IA64.cpp - IA-64 Helpers for Tools ---------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "clang/Driver/Driver.h"
#include "clang/Options/Options.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Option/ArgList.h"
#include "llvm/TargetParser/Host.h"

using namespace clang::driver;
using namespace clang::driver::tools;
using namespace clang;
using namespace llvm::opt;

static StringRef canonicalizeIA64CPU(StringRef Name) {
  return llvm::StringSwitch<StringRef>(Name.lower())
      .Cases({"itanium", "itanium1", "merced"}, "itanium1")
      .Cases({"generic", "itanium2", "mckinley", "madison"}, "itanium2")
      .Cases({"montecito", "montvale", "itanium2-p9000"}, "montecito")
      .Case("tukwila", "tukwila")
      .Cases({"poulson", "kittson"}, "poulson")
      .Default("");
}

std::string ia64::getIA64TargetCPU(const Driver & /*D*/, const ArgList &Args,
                                   const llvm::Triple & /*Triple*/) {
  // Honor last-flag-wins across -mcpu=, /G1 (Itanium 1), and /G2 (Itanium 2).
  if (const Arg *A = Args.getLastArg(options::OPT_mcpu_EQ,
                                     options::OPT__SLASH_G1,
                                     options::OPT__SLASH_G2)) {
    if (A->getOption().matches(options::OPT__SLASH_G1))
      return "itanium1";
    if (A->getOption().matches(options::OPT__SLASH_G2))
      return "itanium2";

    StringRef CPUName = A->getValue();
    if (CPUName == "native") {
      std::string HostCPU = std::string(llvm::sys::getHostCPUName());
      StringRef Canon = canonicalizeIA64CPU(HostCPU);
      return Canon.empty() ? "itanium2" : Canon.str();
    }
    StringRef Canon = canonicalizeIA64CPU(CPUName);
    return Canon.empty() ? std::string(CPUName) : Canon.str();
  }

  return "itanium2";
}

void ia64::getIA64TargetFeatures(const Driver & /*D*/,
                                 const llvm::Triple & /*Triple*/,
                                 const ArgList &Args,
                                 std::vector<StringRef> &Features) {
  if (const Arg *A = Args.getLastArg(options::OPT_mconstant_gp,
                                     options::OPT_mno_constant_gp)) {
    Features.push_back(A->getOption().matches(options::OPT_mconstant_gp)
                           ? "+constant-gp"
                           : "-constant-gp");
  }

  if (const Arg *A =
          Args.getLastArg(options::OPT_mauto_pic, options::OPT_mno_auto_pic)) {
    Features.push_back(A->getOption().matches(options::OPT_mauto_pic)
                           ? "+auto-pic"
                           : "-auto-pic");
  }

  if (const Arg *A = Args.getLastArg(options::OPT_mvolatile_asm_stop,
                                     options::OPT_mno_volatile_asm_stop)) {
    Features.push_back(A->getOption().matches(options::OPT_mvolatile_asm_stop)
                           ? "+volatile-asm-stop"
                           : "-volatile-asm-stop");
  }

  // Map MSVC /QIPF_fr32 and Linux kernel -mfixed-range=f32-f127 to the
  // +reserve-f32-f127 subtarget feature.
  bool ReserveHighFP = Args.hasArg(options::OPT__SLASH_QIPF_fr32);
  if (!ReserveHighFP) {
    for (const Arg *A : Args.filtered(options::OPT_mfixed_range_EQ)) {
      StringRef Spec = A->getValue();
      SmallVector<StringRef, 4> Parts;
      Spec.split(Parts, ',');
      for (StringRef P : Parts) {
        if (P.trim().equals_insensitive("f32-f127"))
          ReserveHighFP = true;
      }
    }
  }
  if (ReserveHighFP)
    Features.push_back("+reserve-f32-f127");
}

void ia64::addIA64TargetArgs(const llvm::Triple & /*Triple*/,
                             const ArgList &Args, ArgStringList &CmdArgs) {
  if (const Arg *A = Args.getLastArg(options::OPT_mtune_EQ)) {
    StringRef Val = A->getValue();
    CmdArgs.push_back("-tune-cpu");
    if (Val == "native") {
      std::string HostCPU = std::string(llvm::sys::getHostCPUName());
      StringRef Canon = canonicalizeIA64CPU(HostCPU);
      CmdArgs.push_back(Args.MakeArgString(Canon.empty() ? "itanium2" : Canon));
    } else {
      StringRef Canon = canonicalizeIA64CPU(Val);
      CmdArgs.push_back(Args.MakeArgString(Canon.empty() ? Val : Canon));
    }
  }

  // Forward arbitrary -mfixed-range=... specifications to the backend.
  std::string FixedRanges;
  for (const Arg *A : Args.filtered(options::OPT_mfixed_range_EQ)) {
    A->claim();
    if (!FixedRanges.empty())
      FixedRanges += ',';
    FixedRanges += A->getValue();
  }
  if (!FixedRanges.empty()) {
    CmdArgs.push_back("-mllvm");
    CmdArgs.push_back(Args.MakeArgString("-ia64-fixed-range=" + FixedRanges));
  }

  // Claim GCC/MSVC IA-64 compatibility flags accepted by the driver.
  Args.ClaimAllArgs(options::OPT__SLASH_QIPF_fr32);
  Args.ClaimAllArgs(options::OPT_msdata);
  Args.ClaimAllArgs(options::OPT_mno_sdata);
  Args.ClaimAllArgs(options::OPT_minline_float_divide_min_latency);
  Args.ClaimAllArgs(options::OPT_minline_float_divide_max_throughput);
  Args.ClaimAllArgs(options::OPT_mno_inline_float_divide);
  Args.ClaimAllArgs(options::OPT_minline_int_divide_min_latency);
  Args.ClaimAllArgs(options::OPT_minline_int_divide_max_throughput);
  Args.ClaimAllArgs(options::OPT_mno_inline_int_divide);
  Args.ClaimAllArgs(options::OPT_minline_sqrt_min_latency);
  Args.ClaimAllArgs(options::OPT_minline_sqrt_max_throughput);
  Args.ClaimAllArgs(options::OPT_mno_inline_sqrt);
  Args.ClaimAllArgs(options::OPT_mregister_names);
  Args.ClaimAllArgs(options::OPT_mno_register_names);
  Args.ClaimAllArgs(options::OPT__SLASH_QIPF_noPIC);
  Args.ClaimAllArgs(options::OPT__SLASH_QIPF_restrict_plabels);
}
