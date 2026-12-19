; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; Verify Windows PowerPC musttail indirect calls (such as C++ vcall thunks)
; lower as frameless descriptor tail-jumps preserving argument registers
; r3-r10 and f1-f13, and direct musttail calls lower as tail branches.

define linkonce_odr void @"??_9Single@@$BA@AA"(ptr noundef %this, ...) {
; CHECK-LABEL: "..??_9Single@@$BA@AA":
; CHECK-NOT:   stwu
; CHECK-NOT:   stwux
; CHECK-NOT:   mflr
; CHECK-NOT:   bctrl
; CHECK:       lwz [[VT:0|11|12]], 0(3)
; CHECK-NEXT:  lwz [[DESC:0|11|12]], 0([[VT]])
; CHECK-DAG:   lwz [[EP:0|11|12]], 0([[DESC]])
; CHECK-DAG:   lwz 2, 4([[DESC]])
; CHECK:       mtctr [[EP]]
; CHECK:       bctr
entry:
  %vtable = load ptr, ptr %this, align 4
  %0 = load ptr, ptr %vtable, align 4
  musttail call void (ptr, ...) %0(ptr noundef nonnull %this, ...)
  ret void
}

define linkonce_odr void @"??_9Multi@@$BBA@AA"(ptr noundef %this, ...) {
; CHECK-LABEL: "..??_9Multi@@$BBA@AA":
; CHECK-NOT:   stwu
; CHECK-NOT:   mflr
; CHECK-NOT:   bctrl
; CHECK:       lwz [[VT:0|11|12]], 0(3)
; CHECK-NEXT:  lwz [[DESC:0|11|12]], 16([[VT]])
; CHECK-DAG:   lwz [[EP:0|11|12]], 0([[DESC]])
; CHECK-DAG:   lwz 2, 4([[DESC]])
; CHECK:       mtctr [[EP]]
; CHECK:       bctr
entry:
  %vtable = load ptr, ptr %this, align 4
  %slot = getelementptr inbounds i8, ptr %vtable, i32 16
  %0 = load ptr, ptr %slot, align 4
  musttail call void (ptr, ...) %0(ptr noundef nonnull %this, ...)
  ret void
}

declare i32 @direct_target(ptr, i32, double)

define i32 @direct_musttail_thunk(ptr %this, i32 %x, double %y) {
; CHECK-LABEL: ..direct_musttail_thunk:
; CHECK-NOT:   stwu
; CHECK-NOT:   mflr
; CHECK:       addi 3, 3, -8
; CHECK:       b ..direct_target
entry:
  %adj = getelementptr inbounds i8, ptr %this, i32 -8
  %r = musttail call i32 @direct_target(ptr %adj, i32 %x, double %y)
  ret i32 %r
}
