; RUN: llvm-ml -m32 /safeseh /Fo %t.obj %s
; RUN: llvm-readobj --sections --symbols --section-data %t.obj | FileCheck %s

.386
.model flat

EXTERN ExtHandler:PROC

.code
MyHandler PROC
    xor eax, eax
    ret
MyHandler ENDP

.SAFESEH MyHandler
.safeseh ExtHandler
END

; CHECK: Name: .sxdata
; CHECK: RawDataSize: 0x8
; CHECK: IMAGE_SCN_LNK_INFO
; CHECK: SectionData (
; CHECK-NEXT: 0000: 08000000 07000000
; CHECK: Symbols [
; CHECK:   Name: @feat.00
; CHECK-NEXT: Value: 17
; CHECK:   StorageClass: Static
; CHECK:   Name: ExtHandler
; CHECK:   ComplexType: Function
; CHECK:   Name: MyHandler
; CHECK:   ComplexType: Function
