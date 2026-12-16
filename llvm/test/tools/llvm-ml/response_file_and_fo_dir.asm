; RUN: rm -rf %t && mkdir -p %t/src %t/out %t/cwd
; RUN: cp %s %t/src/sample.asm
; RUN: echo "/c /nologo /DFOO=42 /Fo%t/out/ %t/src/sample.asm" > %t/args.rsp
; RUN: llvm-ml64 @%t/args.rsp
; RUN: llvm-readobj --sections --section-data %t/out/sample.obj | FileCheck %s
; RUN: cd %t/cwd && llvm-ml64 /c /nologo /DFOO=42 %t/src/sample.asm
; RUN: llvm-readobj --sections --section-data %t/cwd/sample.obj | FileCheck %s

.data
val DD FOO
END

; CHECK: Name: .data
; CHECK: SectionData (
; CHECK-NEXT: 0000: 2A000000
