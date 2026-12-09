; RUN: llvm-ml64 /Gy /Gy- /Flfoo.lst /Sl 80 %s /Fo %t.obj 2>&1 | FileCheck %s --check-prefix=WARN
; RUN: llvm-objdump -d %t.obj | FileCheck %s --check-prefix=DISASM

.code
test_int1 PROC
    int1
    ret
test_int1 ENDP
END

; WARN: ignoring unsupported 'Gy' option
; WARN: ignoring unsupported 'Gy-' option
; WARN: ignoring unsupported 'Fl' option
; WARN: ignoring unsupported 'Sl' option

; DISASM-LABEL: <test_int1>:
; DISASM-NEXT:  f1  int1
; DISASM-NEXT:  c3  retq
