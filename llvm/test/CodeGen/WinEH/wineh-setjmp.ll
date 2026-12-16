; RUN: opt -mtriple=i686-pc-windows-msvc -S -x86-winehstate  < %s | FileCheck %s
; RUN: opt -mtriple=i686-pc-windows-msvc -S -passes=x86-winehstate  < %s | FileCheck %s
target datalayout = "e-m:x-p:32:32-i64:64-f80:32-n8:16:32-a:0:32-S32"
target triple = "i686-pc-windows-msvc"

@jb = external global i8

define i32 @test1() personality ptr @__CxxFrameHandler3 {
entry:
; CHECK-LABEL: define i32 @test1(
; CHECK: %[[eh_reg:.*]] = alloca
; CHECK: %[[gep:.*]] = getelementptr inbounds nuw i8, ptr %[[eh_reg]], i32 12
; CHECK: store i32 -1, ptr %[[gep]]
; CHECK: %[[gep:.*]] = getelementptr inbounds nuw i8, ptr %[[eh_reg]], i32 12
; CHECK: store i32 0, ptr %[[gep]]
; CHECK: %[[lsda:.*]] = call ptr @llvm.x86.seh.lsda(ptr @test1)
; CHECK: invoke i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 3, ptr @__CxxLongjmpUnwind, i32 0, ptr %[[lsda]])
  %inv = invoke i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 0) #2
          to label %invoke.cont unwind label %ehcleanup

invoke.cont:
; CHECK: %[[gep:.*]] = getelementptr inbounds nuw i8, ptr %[[eh_reg]], i32 12
; CHECK: store i32 -1, ptr %[[gep]]
; CHECK: %[[lsda:.*]] = call ptr @llvm.x86.seh.lsda(ptr @test1)
; CHECK: call i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 3, ptr @__CxxLongjmpUnwind, i32 -1, ptr %[[lsda]])
  call i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 0)
  call void @cleanup()
  ret i32 %inv

ehcleanup:
  %cp = cleanuppad within none []
; CHECK: %[[gep:.*]] = getelementptr inbounds nuw i8, ptr %[[eh_reg]], i32 12
; CHECK: %[[load:.*]] = load i32, ptr %[[gep]]
; CHECK: %[[lsda:.*]] = call ptr @llvm.x86.seh.lsda(ptr @test1)
; CHECK: call i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 3, ptr @__CxxLongjmpUnwind, i32 %[[load]], ptr %[[lsda]]) [ "funclet"(token %cp) ]
  %cal = call i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 0) [ "funclet"(token %cp) ]
  call void @cleanup() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

define i32 @test2() personality ptr @_except_handler3 {
entry:
; CHECK-LABEL: define i32 @test2(
; CHECK: %[[eh_reg:.*]] = alloca
; CHECK: %[[gep:.*]] = getelementptr inbounds nuw i8, ptr %[[eh_reg]], i32 20
; CHECK: store i32 -1, ptr %[[gep]]
; CHECK: %[[gep:.*]] = getelementptr inbounds nuw i8, ptr %[[eh_reg]], i32 20
; CHECK: store i32 0, ptr %[[gep]]
; CHECK: invoke i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 2, ptr @__llvm_seh_longjmp_unwind, i32 0)
  %inv = invoke i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 0) #2
          to label %invoke.cont unwind label %ehcleanup

invoke.cont:
; CHECK: %[[gep:.*]] = getelementptr inbounds nuw i8, ptr %[[eh_reg]], i32 20
; CHECK: store i32 -1, ptr %[[gep]]
; CHECK: call i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 2, ptr @__llvm_seh_longjmp_unwind, i32 -1)
  call i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 0)
  call void @cleanup()
  ret i32 %inv

ehcleanup:
  %cp = cleanuppad within none []
  call void @cleanup() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

define i32 @test3() personality ptr @_except_handler4 {
entry:
; CHECK-LABEL: define i32 @test3(
; CHECK: invoke i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 3, ptr @__llvm_seh_longjmp_unwind4, i32 0, ptr @__security_cookie)
  %inv = invoke i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 0) #2
          to label %invoke.cont unwind label %ehcleanup

invoke.cont:
; CHECK: call i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 3, ptr @__llvm_seh_longjmp_unwind4, i32 -2, ptr @__security_cookie)
  call i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 0)
  call void @cleanup()
  ret i32 %inv

ehcleanup:
  %cp = cleanuppad within none []
  call void @cleanup() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; CHECK-LABEL: define internal x86_stdcallcc void @__llvm_seh_longjmp_unwind(ptr %0)
; CHECK-NEXT: entry:
; CHECK-NEXT:   %saved_ebp = load i32, ptr %0, align 4
; CHECK-NEXT:   %reg_ptr = getelementptr inbounds i8, ptr %0, i32 24
; CHECK-NEXT:   %reg = load i32, ptr %reg_ptr, align 4
; CHECK-NEXT:   %adj_ebp = add i32 %reg, 16
; CHECK-NEXT:   store i32 %adj_ebp, ptr %0, align 4
; CHECK-NEXT:   call x86_stdcallcc void @_seh_longjmp_unwind(ptr %0)
; CHECK-NEXT:   store i32 %saved_ebp, ptr %0, align 4
; CHECK-NEXT:   ret void

; CHECK-LABEL: define internal x86_stdcallcc void @__llvm_seh_longjmp_unwind4(ptr %0)
; CHECK-NEXT: entry:
; CHECK-NEXT:   %saved_ebp = load i32, ptr %0, align 4
; CHECK-NEXT:   %reg_ptr = getelementptr inbounds i8, ptr %0, i32 24
; CHECK-NEXT:   %reg = load i32, ptr %reg_ptr, align 4
; CHECK-NEXT:   %adj_ebp = add i32 %reg, 16
; CHECK-NEXT:   store i32 %adj_ebp, ptr %0, align 4
; CHECK-NEXT:   call x86_stdcallcc void @_seh_longjmp_unwind4(ptr %0)
; CHECK-NEXT:   store i32 %saved_ebp, ptr %0, align 4
; CHECK-NEXT:   ret void

; Function Attrs: returns_twice
declare i32 @_setjmp3(ptr, i32, ...) #2

declare i32 @__CxxFrameHandler3(...)

declare i32 @_except_handler3(...)

declare i32 @_except_handler4(...)

declare void @cleanup()

attributes #2 = { returns_twice }
