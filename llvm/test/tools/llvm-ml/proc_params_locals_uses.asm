; RUN: llvm-ml -m32 /Fo %t.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t.obj | FileCheck %s --check-prefix=CHECK-DIS
; RUN: llvm-readobj --symbols %t.obj | FileCheck %s --check-prefix=CHECK-SYM
; RUN: not llvm-ml -m32 /Fo %t.bad1.obj /DBAD_USES_XMM %s 2>&1 | FileCheck %s --check-prefix=CHECK-BAD-XMM
; RUN: not llvm-ml -m32 /Fo %t.bad2.obj /DBAD_USES_BYTE %s 2>&1 | FileCheck %s --check-prefix=CHECK-BAD-BYTE

.386
.model flat, C

PT STRUCT
  x DWORD ?
  y DWORD ?
PT ENDS

.code
P1 PROC C USES ebx esi, a:DWORD, b:DWORD
    LOCAL loc1:DWORD, arr[4]:BYTE, p:PT
    IF SIZEOF a NE 4
      .ERR <SIZEOF param failed>
    ENDIF
    IF SIZEOF arr NE 4 OR LENGTHOF arr NE 4 OR TYPE arr NE 1
      .ERR <SIZEOF/LENGTHOF/TYPE LOCAL array failed>
    ENDIF
    IF SIZEOF p NE 8 OR TYPE p.y NE 4
      .ERR <SIZEOF/TYPE LOCAL struct failed>
    ENDIF
    mov eax, a
    add eax, b
    mov loc1, eax
    mov al, arr[1]
    mov edx, p.y
    ret
P1 ENDP

P2 PROC STDCALL USES edi, a:DWORD, b:WORD
    mov eax, a
    movzx edx, b
    add eax, edx
    ret
P2 ENDP

P3 PROC STDCALL, a:DWORD, b:DWORD
    mov eax, a
    ret 8
P3 ENDP

P4 PROC C, buf:PTR BYTE, cnt:DWORD
    OPTION PROLOGUE:NONE, EPILOGUE:NONE
    mov eax, [esp+4]
    ret
P4 ENDP

OPTION PROLOGUE:PrologueDef, EPILOGUE:EpilogueDef

P5 PROC
    xor eax, eax
    ret
P5 ENDP

IFDEF BAD_USES_XMM
; CHECK-BAD-XMM: error: invalid register 'xmm0' in USES list
BadXmm PROC C USES xmm0
    ret
BadXmm ENDP
ENDIF

IFDEF BAD_USES_BYTE
; CHECK-BAD-BYTE: error: invalid register 'al' in USES list
BadByte PROC C USES al
    ret
BadByte ENDP
ENDIF

END

; CHECK-SYM-DAG: Name: _P1
; CHECK-SYM-DAG: Name: _P2@8
; CHECK-SYM-DAG: Name: _P3@8
; CHECK-SYM-DAG: Name: _P4
; CHECK-SYM-DAG: Name: _P5

; CHECK-DIS-LABEL: <_P1>:
; CHECK-DIS-NEXT:  push ebp
; CHECK-DIS-NEXT:  mov ebp, esp
; CHECK-DIS-NEXT:  sub esp, 0x10
; CHECK-DIS-NEXT:  push ebx
; CHECK-DIS-NEXT:  push esi
; CHECK-DIS-NEXT:  mov eax, dword ptr [ebp + 0x8]
; CHECK-DIS-NEXT:  add eax, dword ptr [ebp + 0xc]
; CHECK-DIS-NEXT:  mov dword ptr [ebp - 0x4], eax
; CHECK-DIS-NEXT:  mov al, byte ptr [ebp - 0x7]
; CHECK-DIS-NEXT:  mov edx, dword ptr [ebp - 0xc]
; CHECK-DIS-NEXT:  pop esi
; CHECK-DIS-NEXT:  pop ebx
; CHECK-DIS-NEXT:  leave
; CHECK-DIS-NEXT:  ret

; CHECK-DIS-LABEL: <_P2@8>:
; CHECK-DIS-NEXT:  push ebp
; CHECK-DIS-NEXT:  mov ebp, esp
; CHECK-DIS-NEXT:  push edi
; CHECK-DIS-NEXT:  mov eax, dword ptr [ebp + 0x8]
; CHECK-DIS-NEXT:  movzx edx, word ptr [ebp + 0xc]
; CHECK-DIS-NEXT:  add eax, edx
; CHECK-DIS-NEXT:  pop edi
; CHECK-DIS-NEXT:  leave
; CHECK-DIS-NEXT:  ret 0x8

; CHECK-DIS-LABEL: <_P3@8>:
; CHECK-DIS-NEXT:  push ebp
; CHECK-DIS-NEXT:  mov ebp, esp
; CHECK-DIS-NEXT:  mov eax, dword ptr [ebp + 0x8]
; CHECK-DIS-NEXT:  leave
; CHECK-DIS-NEXT:  ret 0x8

; CHECK-DIS-LABEL: <_P4>:
; CHECK-DIS-NEXT:  mov eax, dword ptr [esp + 0x4]
; CHECK-DIS-NEXT:  ret

; CHECK-DIS-LABEL: <_P5>:
; CHECK-DIS-NEXT:  xor eax, eax
; CHECK-DIS-NEXT:  ret
