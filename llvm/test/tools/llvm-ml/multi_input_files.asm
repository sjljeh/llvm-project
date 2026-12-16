; RUN: rm -rf %t && mkdir -p %t/out
; RUN: split-file %s %t/src
; RUN: llvm-ml64 /nologo /c /Fo%t/out/ %t/src/a.asm %t/src/b.asm
; RUN: llvm-readobj --symbols %t/out/a.obj | FileCheck %s --check-prefix=CHECK-A
; RUN: llvm-readobj --symbols %t/out/b.obj | FileCheck %s --check-prefix=CHECK-B
; RUN: not llvm-ml64 /nologo /c /Fo%t/single.obj %t/src/a.asm %t/src/b.asm 2>&1 | FileCheck %s --check-prefix=ERR-SINGLE-FO

;--- a.asm
.code
FuncA PROC
    ret
FuncA ENDP
END

;--- b.asm
.code
FuncB PROC
    ret
FuncB ENDP
END

; CHECK-A: Name: FuncA
; CHECK-B: Name: FuncB
; ERR-SINGLE-FO: error: cannot specify single output file '{{.*}}single.obj' with multiple input files
