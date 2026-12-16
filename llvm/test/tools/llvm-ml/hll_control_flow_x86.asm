; RUN: llvm-ml -m32 /c /Fo %t.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t.obj | FileCheck %s

.386
.model flat

.code
TestIfElse PROC
    .IF eax == 0
        mov ebx, 1
    .ELSEIF eax > 5
        mov ebx, 2
    .ELSE
        mov ebx, 3
    .ENDIF
    ret
TestIfElse ENDP

TestWhile PROC
    xor eax, eax
    .WHILE ecx > 0
        dec ecx
        .IF ecx == 3
            .CONTINUE
        .ENDIF
        .BREAK .IF ecx == 1
        inc eax
    .ENDW
    ret
TestWhile ENDP

TestRepeat PROC
    .REPEAT
        inc eax
    .UNTIL eax == 10
    .REPEAT
        inc ebx
    .UNTILCXZ
    ret
TestRepeat ENDP

TestSignedFlags PROC
    .IF SDWORD PTR eax < 0 && !ZERO?
        mov ecx, 1
    .ELSEIF CARRY? || SIGN? || OVERFLOW? || PARITY?
        mov ecx, 2
    .ENDIF
    ret
TestSignedFlags ENDP

END

; CHECK-LABEL: <TestIfElse>:
; CHECK:       cmp eax, 0x0
; CHECK-NEXT:  jne
; CHECK-NEXT:  mov ebx, 0x1
; CHECK-NEXT:  jmp
; CHECK-NEXT:  cmp eax, 0x5
; CHECK-NEXT:  jbe
; CHECK-NEXT:  mov ebx, 0x2
; CHECK-NEXT:  jmp
; CHECK-NEXT:  mov ebx, 0x3
; CHECK-NEXT:  ret

; CHECK-LABEL: <TestWhile>:
; CHECK:       cmp ecx, 0x0
; CHECK-NEXT:  jbe
; CHECK-NEXT:  dec ecx
; CHECK-NEXT:  cmp ecx, 0x3
; CHECK-NEXT:  jne
; CHECK-NEXT:  jmp
; CHECK-NEXT:  cmp ecx, 0x1
; CHECK-NEXT:  je
; CHECK-NEXT:  inc eax
; CHECK-NEXT:  jmp
; CHECK-NEXT:  ret

; CHECK-LABEL: <TestRepeat>:
; CHECK:       inc eax
; CHECK-NEXT:  cmp eax, 0xa
; CHECK-NEXT:  jne
; CHECK-NEXT:  inc ebx
; CHECK-NEXT:  loop
; CHECK-NEXT:  ret

; CHECK-LABEL: <TestSignedFlags>:
; CHECK:       cmp eax, 0x0
; CHECK-NEXT:  jge
; CHECK-NEXT:  je
; CHECK-NEXT:  mov ecx, 0x1
; CHECK-NEXT:  jmp
; CHECK-NEXT:  jb
; CHECK-NEXT:  js
; CHECK-NEXT:  jo
; CHECK-NEXT:  jnp
; CHECK-NEXT:  mov ecx, 0x2
; CHECK-NEXT:  ret
