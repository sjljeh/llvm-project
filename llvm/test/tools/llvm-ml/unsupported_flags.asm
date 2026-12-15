; RUN: llvm-ml64 /Gy /Gy- /Flfoo.lst /Sl 80 %s /Fo %t.obj 2>&1 | FileCheck %s

.code
test_flags PROC
    ret
test_flags ENDP
END

; CHECK: ignoring unsupported 'Gy' option
; CHECK: ignoring unsupported 'Gy-' option
; CHECK: ignoring unsupported 'Fl' option
; CHECK: ignoring unsupported 'Sl' option
