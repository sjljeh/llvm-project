; RUN: llc -mtriple=alpha-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

target datalayout = "e-m:w-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-f64:64-n64-S128"
target triple = "alpha-pc-windows-msvc"

declare void @use_buf(ptr)

; On 32-bit Windows Alpha (PtrTy=i64, PtrMemTy=i32), /GS stack protector must
; load __security_cookie with 4-byte ldl and store into the 4-byte stack guard
; slot with 4-byte stl (never an 8-byte stq that overflows the 4-byte slot).
define i32 @gs_buf(i32 signext %n) sspstrong {
; CHECK-LABEL: gs_buf:
; CHECK:       ldah $[[COOKIE_HI:[0-9]+]],__security_cookie($31) !gprelhigh
; CHECK:       lda $[[COOKIE_PTR:[0-9]+]],__security_cookie($[[COOKIE_HI]]) !gprellow
; CHECK:       ldl $[[COOKIE:[0-9]+]],0($[[COOKIE_PTR]])
; CHECK:       stl $[[COOKIE]],0($[[SLOT_PTR:[0-9]+]])
; CHECK-NOT:   stq $[[COOKIE]],
; CHECK:       bsr $26,$use_buf..ng
; CHECK:       ldl ${{[0-9]+}},0($[[SLOT_PTR]])
; CHECK:       ldl $16,0($[[SLOT_PTR]])
; CHECK:       bsr $26,$__security_check_cookie..ng
entry:
  %buf = alloca [16 x i8], align 1
  call void @use_buf(ptr %buf)
  %v = load i8, ptr %buf, align 1
  %ext = sext i8 %v to i32
  ret i32 %ext
}
