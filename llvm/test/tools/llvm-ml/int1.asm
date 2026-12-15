; RUN: llvm-ml64 %s /Fo %t.obj
; RUN: llvm-objdump -d %t.obj | FileCheck %s

.code
test_int1 PROC
    int1
    ret
test_int1 ENDP
END

; CHECK-LABEL: <test_int1>:
; CHECK-NEXT:  f1  int1
; CHECK-NEXT:  c3  retq
