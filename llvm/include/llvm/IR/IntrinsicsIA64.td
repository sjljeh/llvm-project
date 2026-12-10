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
//   GR: 1024..1151, AR: 3072..3199, CPUID: 3328..3335, CR: 4096..4223,
//   PKR: 5120..5135, RR: 6144..6151, PMD(Pfd): 7168..7185, PMC(Pfc): 7424..7439,
//   ITR(TrI): 8192..8199, DTR(TrD): 8320..8327, IBR(DbI): 8448..8455,
//   DBR(DbD): 8576..8583.
def int_ia64_getreg
    : Intrinsic<[llvm_i64_ty], [llvm_i32_ty],
                [IntrNoMem, IntrHasSideEffects, ImmArg<ArgIndex<0>>]>;
def int_ia64_setreg
    : Intrinsic<[], [llvm_i32_ty, llvm_i64_ty],
                [IntrHasSideEffects, ImmArg<ArgIndex<0>>]>;

// Thread pointer / Windows TEB (r13) and RSE backing store pointer (ar.bsp).
// IntrInaccessibleMemOnly prevents LICM/GVN from hoisting TEB/KPCR r13 reads
// across calls that may change processor/thread context.
def int_ia64_ntcurrentteb
    : Intrinsic<[llvm_ptr_ty], [], [IntrInaccessibleMemOnly]>;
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
def int_ia64_loadrs  : DefaultAttrsIntrinsic<[], [], [IntrHasSideEffects]>;

// Cache line flush and prefetch.
def int_ia64_fc  : Intrinsic<[], [llvm_ptr_ty], [IntrHasSideEffects]>;
def int_ia64_fci : DefaultAttrsIntrinsic<[], [llvm_ptr_ty], [IntrHasSideEffects]>;
def int_ia64_lfetch
    : Intrinsic<[], [llvm_ptr_ty, llvm_i32_ty],
                [IntrHasSideEffects, ImmArg<ArgIndex<1>>]>;

// Translation lookaside buffer (TLB) and VHPT management (Intel SDM Vol. 3).
def int_ia64_thash
    : DefaultAttrsIntrinsic<[llvm_i64_ty], [llvm_i64_ty], [IntrHasSideEffects]>;
def int_ia64_ttag
    : DefaultAttrsIntrinsic<[llvm_i64_ty], [llvm_i64_ty], [IntrHasSideEffects]>;
def int_ia64_tpa
    : DefaultAttrsIntrinsic<[llvm_i64_ty], [llvm_i64_ty], [IntrHasSideEffects]>;
def int_ia64_tak
    : DefaultAttrsIntrinsic<[llvm_i64_ty], [llvm_i64_ty], [IntrHasSideEffects]>;
def int_ia64_ptce
    : DefaultAttrsIntrinsic<[], [llvm_i64_ty], [IntrHasSideEffects]>;
def int_ia64_ptcl
    : DefaultAttrsIntrinsic<[], [llvm_i64_ty, llvm_i64_ty],
                            [IntrHasSideEffects]>;
def int_ia64_ptcg
    : DefaultAttrsIntrinsic<[], [llvm_i64_ty, llvm_i64_ty],
                            [IntrHasSideEffects]>;
def int_ia64_ptcga
    : DefaultAttrsIntrinsic<[], [llvm_i64_ty, llvm_i64_ty],
                            [IntrHasSideEffects]>;
def int_ia64_ptri
    : DefaultAttrsIntrinsic<[], [llvm_i64_ty, llvm_i64_ty],
                            [IntrHasSideEffects]>;
def int_ia64_ptrd
    : DefaultAttrsIntrinsic<[], [llvm_i64_ty, llvm_i64_ty],
                            [IntrHasSideEffects]>;
def int_ia64_itcd
    : DefaultAttrsIntrinsic<[], [llvm_i64_ty], [IntrHasSideEffects]>;
def int_ia64_itci
    : DefaultAttrsIntrinsic<[], [llvm_i64_ty], [IntrHasSideEffects]>;
def int_ia64_itrd
    : DefaultAttrsIntrinsic<[], [llvm_i64_ty, llvm_i64_ty],
                            [IntrHasSideEffects]>;
def int_ia64_itri
    : DefaultAttrsIntrinsic<[], [llvm_i64_ty, llvm_i64_ty],
                            [IntrHasSideEffects]>;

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

// 16-byte atomic compare-8-exchange-16 (cmp8xchg16.{acq,rel}):
//   (ptr Dest, i64 ExchangeHigh, i64 ExchangeLow, i64 Comparand) -> i64 OldLow
def int_ia64_cmp8xchg16_acq
    : DefaultAttrsIntrinsic<[llvm_i64_ty],
                            [llvm_ptr_ty, llvm_i64_ty, llvm_i64_ty, llvm_i64_ty],
                            [IntrHasSideEffects]>;
def int_ia64_cmp8xchg16_rel
    : DefaultAttrsIntrinsic<[llvm_i64_ty],
                            [llvm_ptr_ty, llvm_i64_ty, llvm_i64_ty, llvm_i64_ty],
                            [IntrHasSideEffects]>;

} // let TargetPrefix = "ia64"
