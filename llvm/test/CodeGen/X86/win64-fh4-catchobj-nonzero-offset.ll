; RUN: llc -mtriple=x86_64-pc-windows-msvc -filetype=obj -o - %s | llvm-readobj --unwind - | FileCheck %s

; Verify that under __CxxFrameHandler4 (no UnwindHelp slot), a catch object in
; a function with no CSRs, no calls, and no other locals never lands at
; CatchObjOffset == 0 (which FH4 reserves to mean "no catch object").

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }

@"??_7type_info@@6B@" = external constant ptr
@"??_R0_J@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c"._J" }
@g_caught = dso_local global i64 0, align 8

declare dso_local i32 @__CxxFrameHandler4(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()

define dso_local void @fh4_leaf_catch_i64(ptr %p) personality ptr @__CxxFrameHandler4 {
entry:
  %e = alloca i64, align 8
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  store volatile i32 1, ptr %p, align 4
  invoke void @llvm.seh.try.end()
          to label %try.cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0_J@8", i32 0, ptr %e]
  %v = load i64, ptr %e, align 8
  store i64 %v, ptr @g_caught, align 8
  catchret from %cp to label %try.cont

try.cont:
  ret void
}

; CHECK:      FuncInfo4 {
; CHECK:        Handlers [
; CHECK-NEXT:     Handler {
; CHECK:            Type: ??_R0_J@8
; CHECK-NEXT:       CatchObjOffset: 0x{{[1-9A-F][0-9A-F]*}}
; CHECK-NEXT:       Handler: ?catch$

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}
