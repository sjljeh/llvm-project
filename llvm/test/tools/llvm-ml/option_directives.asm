; RUN: llvm-ml -m32 /Fo %t.obj %s
; RUN: llvm-readobj --symbols %t.obj | FileCheck %s

.386
.model flat

OPTION NOKEYWORD:<stdcall mask length not>
OPTION OLDSTRUCTS, EXPR32, LJMP, M510, READONLY

PreCaseMapStruct STRUCT
    FirstField  DWORD ?
    SecondField DWORD ?
PreCaseMapStruct ENDS

not EQU 10
not_plus_one = not + 1

.data
mask DWORD 123
length DWORD 456
disabled_expr DWORD not_plus_one

.code
OPTION CASEMAP:ALL
AllUpperProc PROC
    ret
AllUpperProc ENDP

OPTION CASEMAP:NONE
ExactCaseProc PROC
    mov eax, PreCaseMapStruct.SecondField
    mov ecx, mask
    mov edx, length
    ret
ExactCaseProc ENDP

OPTION CASEMAP:NOTPUBLIC
OPTION PROC:PRIVATE
DefaultPrivProc PROC
    ret
DefaultPrivProc ENDP

OPTION PROC:PUBLIC
OPTION NOSCOPED
UnscopedDef PROC
SharedLbl:
    ret
UnscopedDef ENDP

UnscopedRef PROC
    jmp SharedLbl
UnscopedRef ENDP

OPTION SCOPED
OPTION LANGUAGE:C
LangCProc PROC
    ret
LangCProc ENDP

END

; CHECK:      Name: ALLUPPERPROC
; CHECK:      StorageClass: External
; CHECK:      Name: ExactCaseProc
; CHECK:      StorageClass: External
; CHECK:      Name: DefaultPrivProc
; CHECK:      StorageClass: Static
; CHECK:      Name: UnscopedDef
; CHECK:      StorageClass: External
; CHECK:      Name: UnscopedRef
; CHECK:      StorageClass: External
; CHECK:      Name: _LangCProc
; CHECK:      StorageClass: External
