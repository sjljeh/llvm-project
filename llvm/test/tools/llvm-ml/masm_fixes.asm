; RUN: not llvm-ml64 -filetype=s %s /Fo - /DERR_ENDS 2>&1 | FileCheck %s --check-prefix=ERR-ENDS

IFDEF ERR_ENDS
myseg SEGMENT PUBLIC 'CODE'
  nop
myseg ENDS
; ERR-ENDS: error: expected section directive before assembly directive
  nop
ENDIF

END
