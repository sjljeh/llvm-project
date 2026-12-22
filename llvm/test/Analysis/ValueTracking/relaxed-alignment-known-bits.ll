; RUN: opt -S -passes=instcombine < %s | FileCheck %s

declare void @escape(ptr)
declare align 8 ptr @get_aligned_ptr()

; Strict alignment (default) folds low bits from alloca, align attr, ret align,
; and !align load metadata.
define i64 @strict_param_align(ptr align 8 %p) {
; CHECK-LABEL: define i64 @strict_param_align(
; CHECK-NEXT:    ret i64 0
  %i = ptrtoint ptr %p to i64
  %m = and i64 %i, 7
  ret i64 %m
}

define i64 @strict_alloca_align() {
; CHECK-LABEL: define i64 @strict_alloca_align() {
; CHECK:         ret i64 0
  %x = alloca i64, align 8
  call void @escape(ptr %x)
  %i = ptrtoint ptr %x to i64
  %m = and i64 %i, 7
  ret i64 %m
}

; Relaxed alignment preserves pointer alignment checks for param align, alloca,
; return align, and !align load metadata.
define i64 @relaxed_param_align(ptr align 8 %p) "relaxed-alignment" {
; CHECK-LABEL: define i64 @relaxed_param_align(
; CHECK-NEXT:    %i = ptrtoint ptr %p to i64
; CHECK-NEXT:    %m = and i64 %i, 7
; CHECK-NEXT:    ret i64 %m
  %i = ptrtoint ptr %p to i64
  %m = and i64 %i, 7
  ret i64 %m
}

define i64 @relaxed_alloca_align() "relaxed-alignment" {
; CHECK-LABEL: define i64 @relaxed_alloca_align()
; CHECK:         %i = ptrtoint ptr %x to i64
; CHECK-NEXT:    %m = and i64 %i, 7
; CHECK-NEXT:    ret i64 %m
  %x = alloca i64, align 8
  call void @escape(ptr %x)
  %i = ptrtoint ptr %x to i64
  %m = and i64 %i, 7
  ret i64 %m
}

define i64 @relaxed_ret_align() "relaxed-alignment" {
; CHECK-LABEL: define i64 @relaxed_ret_align()
; CHECK-NEXT:    %p = call align 8 ptr @get_aligned_ptr()
; CHECK-NEXT:    %i = ptrtoint ptr %p to i64
; CHECK-NEXT:    %m = and i64 %i, 7
; CHECK-NEXT:    ret i64 %m
  %p = call align 8 ptr @get_aligned_ptr()
  %i = ptrtoint ptr %p to i64
  %m = and i64 %i, 7
  ret i64 %m
}

define i64 @relaxed_load_md_align(ptr %slot) "relaxed-alignment" {
; CHECK-LABEL: define i64 @relaxed_load_md_align(
; CHECK-NEXT:    %p = load ptr, ptr %slot, align 8, !align !0
; CHECK-NEXT:    %i = ptrtoint ptr %p to i64
; CHECK-NEXT:    %m = and i64 %i, 7
; CHECK-NEXT:    ret i64 %m
  %p = load ptr, ptr %slot, align 8, !align !0
  %i = ptrtoint ptr %p to i64
  %m = and i64 %i, 7
  ret i64 %m
}

define i1 @relaxed_gep_cmp(ptr align 8 %p) "relaxed-alignment" {
; CHECK-LABEL: define i1 @relaxed_gep_cmp(
; CHECK-NEXT:    %g1 = getelementptr i8, ptr %p, i64 1
; CHECK-NEXT:    %g2 = getelementptr i8, ptr %p, i64 4
; CHECK-NEXT:    %c = icmp ult ptr %g1, %g2
; CHECK-NEXT:    ret i1 %c
  %g1 = getelementptr i8, ptr %p, i64 1
  %g2 = getelementptr i8, ptr %p, i64 4
  %c = icmp ult ptr %g1, %g2
  ret i1 %c
}

!0 = !{i64 8}
