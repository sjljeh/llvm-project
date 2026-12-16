; RUN: llvm-ml64 -filetype=s %s /Fo - | FileCheck %s
; RUN: not llvm-ml64 -filetype=s /DERR_NODOT %s /Fo - 2>&1 | FileCheck %s --check-prefix=ERR
; RUN: not llvm-ml64 -filetype=s /DERR_NODOT_PROC %s /Fo - 2>&1 | FileCheck %s --check-prefix=ERR
; RUN: not llvm-ml64 -filetype=s /DERR_NODOT_MACRO %s /Fo - 2>&1 | FileCheck %s --check-prefix=ERR

OPTION DOTNAME

.code

test_proc PROC
  jmp .local_label
.local_label:
  ret
test_proc ENDP

OPTION NODOTNAME

IFDEF ERR_NODOT
bad_proc PROC
  jmp .bad_label
.bad_label:
  ret
bad_proc ENDP
ENDIF

IFDEF ERR_NODOT_PROC
.bad_proc PROC
  ret
.bad_proc ENDP
ENDIF

IFDEF ERR_NODOT_MACRO
.bad_macro MACRO
  nop
ENDM
ENDIF

; CHECK-LABEL: test_proc:
; CHECK: jmp .local_label
; CHECK-LABEL: .local_label:
; CHECK: ret

; ERR: error:

END
