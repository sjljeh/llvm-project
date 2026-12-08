; RUN: llvm-ml64 -filetype=s %s /Fo - | FileCheck %s

Status RECORD FBusy: 1,
              FCode: 2,
              FError: 5

Wide RECORD Big: 64 = 0ffffffffffffffffh

.code

mov eax, FBusy
mov eax, FCode
mov eax, FError
mov eax, MASK FBusy
mov eax, MASK FCode
mov eax, MASK FError
mov eax, MASK Status
mov rax, MASK Big

; CHECK: mov eax, 7
; CHECK: mov eax, 5
; CHECK: mov eax, 0
; CHECK: mov eax, 128
; CHECK: mov eax, 96
; CHECK: mov eax, 31
; CHECK: mov eax, 255
; CHECK: mov rax, -1

END
