//===-- IA64TargetInfo.h - IA-64 Target Implementation ----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_TARGETINFO_IA64TARGETINFO_H
#define LLVM_LIB_TARGET_IA64_TARGETINFO_IA64TARGETINFO_H

namespace llvm {

class Target;

Target &getTheIA64Target();

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_TARGETINFO_IA64TARGETINFO_H
