; RUN: llc -mtriple=powerpcle-pc-windows-msvc -filetype=obj < %s | llvm-readobj --symbols - | FileCheck %s

; Verify IMAGE_SYM_DTYPE_FUNCTION (ComplexType: Function (0x2)) is set on
; PowerPC COFF "..func" code entry symbols and function entry aliases, and NOT
; on ".rdata" function descriptors or descriptor aliases.

@global_var = dso_local global i32 7, align 4
@alias_data = dso_local alias i32, ptr @global_var
@alias_fn = dso_local alias i32 (i32), ptr @ext_fn

define dso_local i32 @ext_fn(i32 %x) {
entry:
  %r = call i32 @static_fn(i32 %x)
  ret i32 %r
}

define internal i32 @static_fn(i32 %x) noinline {
entry:
  %y = add i32 %x, 1
  ret i32 %y
}

; CHECK:      Name: ..ext_fn
; CHECK-NEXT: Value:
; CHECK-NEXT: Section: .text
; CHECK-NEXT: BaseType: Null (0x0)
; CHECK-NEXT: ComplexType: Function (0x2)
; CHECK-NEXT: StorageClass: External

; CHECK:      Name: ext_fn
; CHECK-NEXT: Value:
; CHECK-NEXT: Section: .rdata
; CHECK-NEXT: BaseType: Null (0x0)
; CHECK-NEXT: ComplexType: Null (0x0)
; CHECK-NEXT: StorageClass: External

; CHECK:      Name: ..static_fn
; CHECK-NEXT: Value:
; CHECK-NEXT: Section: .text
; CHECK-NEXT: BaseType: Null (0x0)
; CHECK-NEXT: ComplexType: Function (0x2)
; CHECK-NEXT: StorageClass: Static

; CHECK:      Name: static_fn
; CHECK-NEXT: Value:
; CHECK-NEXT: Section: .rdata
; CHECK-NEXT: BaseType: Null (0x0)
; CHECK-NEXT: ComplexType: Null (0x0)
; CHECK-NEXT: StorageClass: Static

; CHECK:      Name: alias_fn
; CHECK-NEXT: Value:
; CHECK-NEXT: Section: .rdata
; CHECK-NEXT: BaseType: Null (0x0)
; CHECK-NEXT: ComplexType: Null (0x0)
; CHECK-NEXT: StorageClass: External

; CHECK:      Name: ..alias_fn
; CHECK-NEXT: Value:
; CHECK-NEXT: Section: .text
; CHECK-NEXT: BaseType: Null (0x0)
; CHECK-NEXT: ComplexType: Function (0x2)
; CHECK-NEXT: StorageClass: External
