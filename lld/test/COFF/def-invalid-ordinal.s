# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj a.s -o a.obj

# Ordinal 0 and ordinal > 65535 must be rejected as invalid ordinals.
# RUN: env LLD_IN_TEST=1 not lld-link /dll /noentry /def:zero.def /out:zero.dll a.obj 2>&1 | FileCheck %s --check-prefix=ZERO
# RUN: env LLD_IN_TEST=1 not lld-link /dll /noentry /def:zero-space.def /out:zero-space.dll a.obj 2>&1 | FileCheck %s --check-prefix=ZERO
# ZERO: invalid ordinal: 0

# RUN: env LLD_IN_TEST=1 not lld-link /dll /noentry /def:big.def /out:big.dll a.obj 2>&1 | FileCheck %s --check-prefix=BIG
# RUN: env LLD_IN_TEST=1 not lld-link /dll /noentry /def:big-space.def /out:big-space.dll a.obj 2>&1 | FileCheck %s --check-prefix=BIG
# BIG: invalid ordinal: 65536

# Valid max ordinal 65535 succeeds.
# RUN: lld-link /dll /noentry /def:max.def /out:max.dll a.obj

#--- a.s
.text
.globl fn_a
fn_a:
  ret

#--- zero.def
EXPORTS
  fn_a @0

#--- zero-space.def
EXPORTS
  fn_a @ 0

#--- big.def
EXPORTS
  fn_a @65536

#--- big-space.def
EXPORTS
  fn_a @ 65536

#--- max.def
EXPORTS
  fn_a @65535
