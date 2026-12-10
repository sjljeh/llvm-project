//===- IntrinsicsAlpha.td - Defines Alpha intrinsics -------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

let TargetPrefix = "alpha" in {
  class AlphaPureInt<list<LLVMType> ret_types, list<LLVMType> param_types>
      : DefaultAttrsIntrinsic<ret_types, param_types, [IntrNoMem]>;

  // PALcode, barrier, and system intrinsics.
  def int_alpha_rdteb
      : DefaultAttrsIntrinsic<[llvm_i64_ty], [], [IntrHasSideEffects]>;
  def int_alpha_mb
      : DefaultAttrsIntrinsic<[], [], [IntrHasSideEffects]>;
  def int_alpha_wmb
      : DefaultAttrsIntrinsic<[], [], [IntrHasSideEffects]>;
  def int_alpha_trapb
      : DefaultAttrsIntrinsic<[], [], [IntrHasSideEffects]>;
  def int_alpha_excb
      : DefaultAttrsIntrinsic<[], [], [IntrHasSideEffects]>;
  def int_alpha_rpcc
      : DefaultAttrsIntrinsic<[llvm_i64_ty], [], [IntrHasSideEffects]>;
  def int_alpha_callpal
      : DefaultAttrsIntrinsic<[], [llvm_i64_ty],
                              [IntrHasSideEffects, ImmArg<ArgIndex<0>>]>;
  def int_alpha_gentrap
      : DefaultAttrsIntrinsic<[], [llvm_i64_ty], [IntrHasSideEffects]>;

  // Architectural arithmetic, byte-manipulation, and feature query intrinsics.
  def int_alpha_umulh
      : ClangBuiltin<"__builtin_alpha_umulh">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_amask
      : ClangBuiltin<"__builtin_alpha_amask">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty]>;
  def int_alpha_implver
      : ClangBuiltin<"__builtin_alpha_implver">,
        AlphaPureInt<[llvm_i64_ty], []>;
  def int_alpha_cmpbge
      : ClangBuiltin<"__builtin_alpha_cmpbge">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_zap
      : ClangBuiltin<"__builtin_alpha_zap">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_zapnot
      : ClangBuiltin<"__builtin_alpha_zapnot">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;

  // Motion Video Instructions (MVI / MAX extension).
  def int_alpha_minub8
      : ClangBuiltin<"__builtin_alpha_minub8">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_minsb8
      : ClangBuiltin<"__builtin_alpha_minsb8">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_minuw4
      : ClangBuiltin<"__builtin_alpha_minuw4">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_minsw4
      : ClangBuiltin<"__builtin_alpha_minsw4">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_maxub8
      : ClangBuiltin<"__builtin_alpha_maxub8">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_maxsb8
      : ClangBuiltin<"__builtin_alpha_maxsb8">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_maxuw4
      : ClangBuiltin<"__builtin_alpha_maxuw4">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_maxsw4
      : ClangBuiltin<"__builtin_alpha_maxsw4">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_perr
      : ClangBuiltin<"__builtin_alpha_perr">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty, llvm_i64_ty]>;
  def int_alpha_pklb
      : ClangBuiltin<"__builtin_alpha_pklb">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty]>;
  def int_alpha_pkwb
      : ClangBuiltin<"__builtin_alpha_pkwb">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty]>;
  def int_alpha_unpkbl
      : ClangBuiltin<"__builtin_alpha_unpkbl">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty]>;
  def int_alpha_unpkbw
      : ClangBuiltin<"__builtin_alpha_unpkbw">,
        AlphaPureInt<[llvm_i64_ty], [llvm_i64_ty]>;
}
