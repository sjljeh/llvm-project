; RUN: llvm-ml -m32 /c /Fo %t32.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t32.obj | FileCheck %s --check-prefix=CHECK32
; RUN: llvm-ml64 /c /Fo %t64.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t64.obj | FileCheck %s --check-prefix=CHECK64

Node STRUCT
    val DWORD ?
    nxt DWORD ?
Node ENDS

.code
GetNext PROC
IFNDEF RAX
    ASSUME ebx:PTR Node
    mov eax, [ebx].nxt
    mov edx, [ebx].val
    ASSUME ebx:NOTHING
ELSE
    ASSUME rcx:PTR Node
    mov eax, [rcx].nxt
    mov edx, [rcx].val
    ASSUME NOTHING
ENDIF
    ret
GetNext ENDP
END

; CHECK32-LABEL: <GetNext>:
; CHECK32-NEXT:  mov eax, dword ptr [ebx + 0x4]
; CHECK32-NEXT:  mov edx, dword ptr [ebx]
; CHECK32-NEXT:  ret

; CHECK64-LABEL: <GetNext>:
; CHECK64-NEXT:  mov eax, dword ptr [rcx + 0x4]
; CHECK64-NEXT:  mov edx, dword ptr [rcx]
; CHECK64-NEXT:  ret
