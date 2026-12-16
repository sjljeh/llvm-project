; RUN: llvm-ml64 -filetype=s %s /Fo - | FileCheck %s
; RUN: not llvm-ml64 -filetype=s %s /Fo - /DERR_ENDS 2>&1 | FileCheck %s --check-prefix=ERR-ENDS

IFDEF ERR_ENDS
myseg SEGMENT PUBLIC 'CODE'
  nop
myseg ENDS
; ERR-ENDS: error: expected section directive before assembly directive
  nop
ENDIF

OPTION DOTNAME

.MyStruct STRUCT
  pad DWORD ?
  field DWORD ?
.MyStruct ENDS

.code

field_off EQU .MyStruct.field

MyProc PROC
  mov eax, field_off
  ret
MyProc ENDP

IFDEF NoSuchSymbol
  mov eax, 1
ELSEIFDEF MyProc
  mov eax, 2
ENDIF

.ERRNDEF MyProc, should be defined

; CHECK-LABEL: MyProc:
; CHECK: mov eax, 4
; CHECK: ret
; CHECK: mov eax, 2

END
