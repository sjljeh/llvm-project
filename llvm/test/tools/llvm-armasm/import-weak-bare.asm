; REQUIRES: aarch64-registered-target
; Verify IMPORT sym, WEAK (without fallback) and EXTERN sym, WEAK.
; RUN: llvm-armasm64 %s %t.obj
; RUN: llvm-readobj --symbols %t.obj | FileCheck %s

        IMPORT weak_ext, WEAK
        EXTERN unused_weak_ext, WEAK

        AREA |.text|, CODE, READONLY
        EXPORT f
f       PROC
        ret
        ENDP
        END

; CHECK:      Name: weak_ext
; CHECK-NEXT: Value: 0
; CHECK-NEXT: Section: IMAGE_SYM_UNDEFINED (0)
; CHECK-NEXT: BaseType: Null
; CHECK-NEXT: ComplexType: Null
; CHECK-NEXT: StorageClass: External
; CHECK-NOT:  Name: unused_weak_ext
