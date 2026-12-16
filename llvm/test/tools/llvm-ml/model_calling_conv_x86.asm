; RUN: llvm-ml -m32 /Fo %t.obj %s
; RUN: llvm-readobj --symbols %t.obj | FileCheck %s
; RUN: llvm-ml64 /Fo %t64.obj %s
; RUN: llvm-readobj --symbols %t64.obj | FileCheck %s --check-prefix=CHECK64

.386
.model flat, C

EXTERN ExtDefault:NEAR
EXTERN SYSCALL ExtSys:NEAR
EXTERN C ExtC:DWORD

PUBLIC PubDefault
PUBLIC SYSCALL PubSys
PUBLIC C PubC
PUBLIC PASCAL PubPas
PUBLIC ProcStd

.data
PubDefault DD 1
PubSys DD 2
PubC DD 3
PubPas DD 4

.code
ProcDefault PROC
    call ExtDefault
    call ExtSys
    mov eax, ExtC
    ret
ProcDefault ENDP

ProcSys PROC SYSCALL
    ret
ProcSys ENDP

ProcStd PROC STDCALL
    ret
ProcStd ENDP

ProcFast PROC FASTCALL
    ret
ProcFast ENDP

END

; CHECK-DAG: Name: _ExtDefault
; CHECK-DAG: Name: ExtSys
; CHECK-DAG: Name: _ExtC
; CHECK-DAG: Name: _PubDefault
; CHECK-DAG: Name: PubSys
; CHECK-DAG: Name: _PubC
; CHECK-DAG: Name: PUBPAS
; CHECK-DAG: Name: _ProcDefault
; CHECK-DAG: Name: ProcSys
; CHECK-DAG: Name: _ProcStd@0
; CHECK-DAG: Name: @ProcFast@0

; CHECK64-DAG: Name: ExtDefault
; CHECK64-DAG: Name: ExtSys
; CHECK64-DAG: Name: ExtC
; CHECK64-DAG: Name: PubDefault
; CHECK64-DAG: Name: PubSys
; CHECK64-DAG: Name: PubC
; CHECK64-DAG: Name: PubPas
; CHECK64-DAG: Name: ProcDefault
; CHECK64-DAG: Name: ProcSys
; CHECK64-DAG: Name: ProcStd
; CHECK64-DAG: Name: ProcFast
