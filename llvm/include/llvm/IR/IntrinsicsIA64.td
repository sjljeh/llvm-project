//===- IntrinsicsIA64.td - Defines IA-64 intrinsics --------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file defines all of the Intel Itanium (IA-64) target-specific
// intrinsics.
//
//===----------------------------------------------------------------------===//

let TargetPrefix = "ia64" in {

// Architectural register access by Microsoft CodeView CV_IA64_* register ID:
//   BR: 512..519, Preds: 768, IP: 1016, UM: 1017, PSR: 1019,
//   GR: 1024..1151, AR: 3072..3199, CR: 4096..4223.
def int_ia64_getreg
    : Intrinsic<[llvm_i64_ty], [llvm_i32_ty],
                [IntrNoMem, IntrHasSideEffects, ImmArg<ArgIndex<0>>]>;
def int_ia64_setreg
    : Intrinsic<[], [llvm_i32_ty, llvm_i64_ty],
                [IntrHasSideEffects, ImmArg<ArgIndex<0>>]>;

// Thread pointer / Windows TEB (r13) and RSE backing store pointer (ar.bsp).
def int_ia64_ntcurrentteb : Intrinsic<[llvm_ptr_ty], [], [IntrNoMem]>;
def int_ia64_bsp
    : Intrinsic<[llvm_ptr_ty], [], [IntrNoMem, IntrHasSideEffects]>;

// Memory ordering, cache, ALAT, serialization, and RSE barriers.
def int_ia64_mf      : Intrinsic<[], [], [IntrHasSideEffects]>;
def int_ia64_mfa     : Intrinsic<[], [], [IntrHasSideEffects]>;
def int_ia64_synci   : Intrinsic<[], [], [IntrHasSideEffects]>;
def int_ia64_isrlz   : Intrinsic<[], [], [IntrHasSideEffects]>;
def int_ia64_dsrlz   : Intrinsic<[], [], [IntrHasSideEffects]>;
def int_ia64_invala  : Intrinsic<[], [], [IntrHasSideEffects]>;
def int_ia64_fwb     : Intrinsic<[], [], [IntrHasSideEffects]>;
def int_ia64_flushrs : Intrinsic<[], [], [IntrHasSideEffects]>;

// Cache line flush and prefetch.
def int_ia64_fc : Intrinsic<[], [llvm_ptr_ty], [IntrHasSideEffects]>;
def int_ia64_lfetch
    : Intrinsic<[], [llvm_ptr_ty, llvm_i32_ty],
                [IntrHasSideEffects, ImmArg<ArgIndex<1>>]>;

// Processor yield, software break, and PSR system/user mask operations.
def int_ia64_yield : Intrinsic<[], [], [IntrHasSideEffects]>;
def int_ia64_break
    : Intrinsic<[], [llvm_i32_ty], [IntrHasSideEffects, ImmArg<ArgIndex<0>>]>;
def int_ia64_rsm
    : Intrinsic<[], [llvm_i32_ty], [IntrHasSideEffects, ImmArg<ArgIndex<0>>]>;
def int_ia64_ssm
    : Intrinsic<[], [llvm_i32_ty], [IntrHasSideEffects, ImmArg<ArgIndex<0>>]>;
def int_ia64_rum
    : Intrinsic<[], [llvm_i32_ty], [IntrHasSideEffects, ImmArg<ArgIndex<0>>]>;
def int_ia64_sum
    : Intrinsic<[], [llvm_i32_ty], [IntrHasSideEffects, ImmArg<ArgIndex<0>>]>;

// Bit-manipulation and wide multiply intrinsics.
def int_ia64_popcnt
    : Intrinsic<[llvm_i64_ty], [llvm_i64_ty], [IntrNoMem, IntrSpeculatable]>;
def int_ia64_umulh
    : Intrinsic<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty],
                [IntrNoMem, IntrSpeculatable]>;
def int_ia64_mulh
    : Intrinsic<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty],
                [IntrNoMem, IntrSpeculatable]>;

// Atomic fetch-and-add semaphore instructions (inc3 in {-16,-8,-4,-1,1,4,8,16}).
def int_ia64_fetchadd4_acq
    : Intrinsic<[llvm_i32_ty], [llvm_ptr_ty, llvm_i32_ty],
                [IntrArgMemOnly, ImmArg<ArgIndex<1>>]>;
def int_ia64_fetchadd4_rel
    : Intrinsic<[llvm_i32_ty], [llvm_ptr_ty, llvm_i32_ty],
                [IntrArgMemOnly, ImmArg<ArgIndex<1>>]>;
def int_ia64_fetchadd8_acq
    : Intrinsic<[llvm_i64_ty], [llvm_ptr_ty, llvm_i64_ty],
                [IntrArgMemOnly, ImmArg<ArgIndex<1>>]>;
def int_ia64_fetchadd8_rel
    : Intrinsic<[llvm_i64_ty], [llvm_ptr_ty, llvm_i64_ty],
                [IntrArgMemOnly, ImmArg<ArgIndex<1>>]>;

} // let TargetPrefix = "ia64"
