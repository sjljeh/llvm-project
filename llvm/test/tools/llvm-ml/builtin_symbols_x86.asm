; RUN: llvm-ml -m32 -filetype=s %s /Fo - | FileCheck %s

.686p
.model flat, c

.data
; CHECK-LABEL: vals_686p_c:
; CHECK-NEXT: .long 4
; CHECK-NEXT: .long 3551
; CHECK-NEXT: .long 7
; CHECK-NEXT: .long 1
; CHECK-NEXT: .long 0
; CHECK-NEXT: .long 0
vals_686p_c:
    dd @WordSize, @Cpu, @Model, @Interface, @CodeSize, @DataSize

.386
.model flat, stdcall
; CHECK-LABEL: vals_386_stdcall:
; CHECK-NEXT: .long 3343
; CHECK-NEXT: .long 3
vals_386_stdcall:
    dd @Cpu, @Interface

END
