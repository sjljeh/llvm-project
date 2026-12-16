; RUN: llvm-ml -m32 /Fo %t.obj %s
; RUN: llvm-readobj --symbols %t.obj | FileCheck %s

.386
.model flat

IF 0
  IF 1
    ActiveInsideInactive DD 1
  ELSE : trailing comment typo in inactive block
    AlsoInactive DD 2
  ENDIF : ~INNER
ENDIF

.data
ActiveAfter DD 42

END

; CHECK-NOT: ActiveInsideInactive
; CHECK-NOT: AlsoInactive
; CHECK: Name: ActiveAfter
