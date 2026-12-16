; RUN: llvm-ml64 -filetype=s %s /Fo - | FileCheck %s

.data

; CHECK-LABEL: v0:
; CHECK-NEXT: .long 17
v0  dd 1 + 2 SHL 3

; CHECK-LABEL: v1:
; CHECK-NEXT: .long 244
v1  dd 0F0h OR 1 SHL 2

; CHECK-LABEL: v2:
; CHECK-NEXT: .long 3
v2  dd 3 AND 1 EQ 1

; CHECK-LABEL: v3:
; CHECK-NEXT: .long 1
v3  dd 1 OR 2 AND 0

; CHECK-LABEL: v4:
; CHECK-NEXT: .long 2
v4  dd 17 MOD 5

; CHECK-LABEL: v5:
; CHECK-NEXT: .long 12
v5  dd 10 + 17 MOD 5

; CHECK-LABEL: v6:
; CHECK-NEXT: .long 16
v6  dd 16 SHR 1 * 2

; CHECK-LABEL: v7:
; CHECK-NEXT: .long 12
v7  dd 2 * 3 SHL 1

; CHECK-LABEL: v8:
; CHECK-NEXT: .long 12
v8  dd 1 SHL 2 * 3

; CHECK-LABEL: v9:
; CHECK-NEXT: .long 6
v9  dd 3 XOR 1 OR 4

; CHECK-LABEL: v10:
; CHECK-NEXT: .long 6
v10 dd 4 OR 3 XOR 1

; CHECK-LABEL: v11:
; CHECK-NEXT: .long 5
v11 dd NOT 0 AND 5

; CHECK-LABEL: v12:
; CHECK-NEXT: .long -1
v12 dd NOT 1 EQ 0

; CHECK-LABEL: v13:
; CHECK-NEXT: .long -4
v13 dd NOT 1 + 2

; CHECK-LABEL: v14:
; CHECK-NEXT: .long -2
v14 dd 1 + NOT 2

; CHECK-LABEL: v15:
; CHECK-NEXT: .long 2
v15 dd NOT 1 AND 3

; CHECK-LABEL: v16:
; CHECK-NEXT: .long -1
v16 dd 1 + 2 EQ 3

; CHECK-LABEL: v17:
; CHECK-NEXT: .long 14
v17 dd 2 + 3 * 4

END
