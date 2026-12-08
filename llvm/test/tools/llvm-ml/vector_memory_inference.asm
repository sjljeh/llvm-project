; RUN: llvm-ml64 -filetype=s %s /Fo - | FileCheck %s
; RUN: not llvm-ml64 -filetype=s %s /Fo - /DERR 2>&1 | FileCheck %s --check-prefix=ERR

.const
dword_val DWORD 1
scalar QWORD 1
vector QWORD 1, 2

.code
test_proc PROC
  vmovapd xmm0, vector
  vmovapd vector, xmm0
  andpd xmm0, scalar
IFDEF ERR
; ERR: error: invalid operand for instruction
  movsd xmm0, dword_val
ENDIF
  ret
test_proc ENDP

; CHECK-LABEL: test_proc:
; CHECK: vmovapd xmm0, xmmword ptr [rip + vector]
; CHECK: vmovapd xmmword ptr [rip + vector], xmm0
; CHECK: andpd xmm0, xmmword ptr [rip + scalar]

END
