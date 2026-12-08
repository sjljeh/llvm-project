; RUN: llvm-ml64 -filetype=s %s /Fo - | FileCheck %s
; RUN: not llvm-ml64 -filetype=s %s /Fo - /DERR_DOLLAR 2>&1 | FileCheck %s --check-prefix=ERR-DOLLAR
; RUN: not llvm-ml64 -filetype=s %s /Fo - /DERR_ENDS 2>&1 | FileCheck %s --check-prefix=ERR-ENDS

IFDEF ERR_DOLLAR
; ERR-DOLLAR: error: expected section directive before assembly directive
bad_loc = $
ENDIF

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

OR_MACRO MACRO Val
  mov eax, Val
ENDM

.code

field_off EQU .MyStruct.field

MyProc PROC
  mov eax, field_off
  OR_MACRO %(1+2) OR 4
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
; CHECK: mov eax, 7
; CHECK: ret
; CHECK: mov eax, 2

END
