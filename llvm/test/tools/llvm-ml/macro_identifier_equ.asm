; RUN: llvm-ml64 /Cp -filetype=s %s /Fo - | FileCheck %s

OPTION DOTNAME

.PROC MACRO name
current_proc EQU %name
%name PROC FRAME
ENDM

.ENDP MACRO
%current_proc ENDP
ENDM

.ENDP_NO_PERCENT MACRO
current_proc ENDP
ENDM

.code
.PROC TestProc
  .ENDPROLOG
  ret
.ENDP

.PROC TestProc2
  .ENDPROLOG
  ret
.ENDP_NO_PERCENT

; CHECK-LABEL: TestProc:
; CHECK: ret
; CHECK-LABEL: TestProc2:
; CHECK: ret

END
