; RUN: llvm-ml -m32 /safeseh /Fo %t.obj %s
; RUN: llvm-readobj --sections --symbols --section-data %t.obj | FileCheck %s
; RUN: llvm-ml -m32 /safeseh /DFORWARD_C /Fo %t.fwd.obj %s
; RUN: llvm-readobj --sections --symbols --section-data %t.fwd.obj | FileCheck %s --check-prefix=CHECK-FWD

.386
IFDEF FORWARD_C
.model flat, C

.SAFESEH FwdC
.SAFESEH FwdStd

.code
FwdC PROC
    mov eax, 1
    ret
FwdC ENDP

FwdStd PROC STDCALL a:DWORD, b:DWORD
    mov eax, a
    add eax, b
    ret
FwdStd ENDP
ELSE
.model flat

EXTERN ExtHandler:PROC

.code
MyHandler PROC
    xor eax, eax
    ret
MyHandler ENDP

.SAFESEH MyHandler
.safeseh ExtHandler
ENDIF
END

; CHECK: Name: .sxdata
; CHECK: RawDataSize: 0x8
; CHECK: IMAGE_SCN_LNK_INFO
; CHECK: SectionData (
; CHECK-NEXT: 0000: 08000000 07000000
; CHECK: Symbols [
; CHECK:   Name: @feat.00
; CHECK-NEXT: Value: 17
; CHECK-NEXT: Section: IMAGE_SYM_ABSOLUTE
; CHECK-NEXT: BaseType: Null
; CHECK-NEXT: ComplexType: Null
; CHECK-NEXT: StorageClass: Static
; CHECK:   Name: ExtHandler
; CHECK:   ComplexType: Function
; CHECK:   Name: MyHandler
; CHECK:   ComplexType: Function

; Forward-referenced .SAFESEH under .model flat, C must resolve to the
; decorated PROC symbols (_FwdC, _FwdStd@8), never leaving undecorated
; undefined symbols behind.
; CHECK-FWD: Name: .sxdata
; CHECK-FWD: RawDataSize: 0x8
; CHECK-FWD: IMAGE_SCN_LNK_INFO
; CHECK-FWD: Symbols [
; CHECK-FWD-NOT: Name: FwdC{{$}}
; CHECK-FWD-NOT: Name: FwdStd{{$}}
; CHECK-FWD:   Name: @feat.00
; CHECK-FWD-NEXT: Value: 17
; CHECK-FWD:   StorageClass: Static
; CHECK-FWD:   Name: _FwdC
; CHECK-FWD-NEXT: Value: 0
; CHECK-FWD-NEXT: Section: .text
; CHECK-FWD:   Name: _FwdStd@8
; CHECK-FWD:   Section: .text
