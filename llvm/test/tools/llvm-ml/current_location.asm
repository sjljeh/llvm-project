; RUN: llvm-ml64 %s /Fo %t.obj
; RUN: llvm-readobj --relocations --hex-dump=.data %t.obj | FileCheck %s
; RUN: not llvm-ml64 -filetype=s %s /Fo - /DERR_DOLLAR 2>&1 | FileCheck %s --check-prefix=ERR-DOLLAR
; RUN: not llvm-ml64 -filetype=s %s /Fo - /DERR_DOT 2>&1 | FileCheck %s --check-prefix=ERR-DOT

IFDEF ERR_DOLLAR
; ERR-DOLLAR: error: expected section directive before assembly directive
bad_loc = $
ENDIF

IFDEF ERR_DOT
; ERR-DOT: error: expected section directive before assembly directive
bad_dot = .
ENDIF

.data
start_d:
  DB 1, 2, $ - start_d
  DD 0, $ - start_d
  DW 0, $ - start_d
  DQ 0, $ - start_d
  DB 4 DUP ($ - start_d)
  DB 2 DUP ($ - start_d, $ - start_d + 1)

.code

jmp $ + 2
ret

; CHECK: Relocations [
; CHECK-NEXT: ]
; CHECK: Hex dump of section '.data':
; CHECK-NEXT: 0x00000000 01020200 00000007 00000000 000d0000
; CHECK-NEXT: 0x00000010 00000000 00000017 00000000 0000001f
; CHECK-NEXT: 0x00000020 20212223 252527

END
