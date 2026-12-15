; RUN: llvm-ml64 -filetype=s %s /Fo - | FileCheck %s
; RUN: not llvm-ml -filetype=s %s /Fo - /DERR_WIDE32 2>&1 | FileCheck %s --check-prefix=ERR-WIDE32
; RUN: not llvm-ml64 -filetype=s %s /Fo - /DERR_WIDE64 2>&1 | FileCheck %s --check-prefix=ERR-WIDE64

IFDEF ERR_WIDE32
; ERR-WIDE32: error: record width must be between 1 and 32 bits
TooWide32 RECORD Bad32: 33
ENDIF

IFDEF ERR_WIDE64
; ERR-WIDE64: error: record width must be between 1 and 64 bits
TooWide64 RECORD Bad64: 65
ENDIF

Status RECORD FBusy: 1,
              FCode: 2,
              FError: 5

Split64 RECORD High: 31 = 1, Low: 33 = 2

Wide RECORD Big: 64

.code

mov eax, FBusy
mov eax, FCode
mov eax, FError
mov eax, MASK FBusy
mov eax, MASK FCode
mov eax, MASK FError
mov eax, MASK Status
mov eax, High
mov eax, Low
mov rax, MASK High
mov rax, MASK Low
mov rax, MASK Big

; CHECK: mov eax, 7
; CHECK: mov eax, 5
; CHECK: mov eax, 0
; CHECK: mov eax, 128
; CHECK: mov eax, 96
; CHECK: mov eax, 31
; CHECK: mov eax, 255
; CHECK: mov eax, 33
; CHECK: mov eax, 0
; CHECK: movabs rax, -8589934592
; CHECK: movabs rax, 8589934591
; CHECK: mov rax, -1

END
