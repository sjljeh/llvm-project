# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj a.s -o a.obj

# Duplicate export for the same symbol with the same ordinal (mixing NONAME and
# named) must warn (LNK4197) and keep the first spec, matching link.exe.
# RUN: lld-link /dll /noentry /def:same.def /out:same.dll a.obj 2>&1 | FileCheck %s --check-prefix=WARN
# RUN: lld-link /dll /noentry /def:same.def /ignore:4197 /out:same2.dll a.obj 2>&1 | count 0
# WARN: warning: duplicate /def option: fn_a

# Distinct symbols sharing the same ordinal must still fail.
# RUN: env LLD_IN_TEST=1 not lld-link /dll /noentry /def:diff.def /out:diff.dll a.obj 2>&1 | FileCheck %s --check-prefix=ERR
# ERR: error: duplicate export ordinal: fn_b

#--- a.s
.text
.globl fn_a, fn_b
fn_a:
  ret
fn_b:
  ret

#--- same.def
EXPORTS
  fn_a @5 NONAME
  fn_a @5

#--- diff.def
EXPORTS
  fn_a @5
  fn_b @5
