; RUN: not llvm-armasm -nologo %S/Inputs/indented-eq-err.asm %t.err.obj 2>&1 | FileCheck %s
; CHECK: error A2034:
