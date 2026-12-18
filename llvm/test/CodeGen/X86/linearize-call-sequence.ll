; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 -pre-RA-sched=linearize -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,WIN64
; RUN: llc -mtriple=x86_64-unknown-linux-gnu -O2 -pre-RA-sched=linearize -verify-machineinstrs < %s | FileCheck %s --check-prefix=LINUX64
; RUN: llc -mtriple=i686-pc-windows-msvc -O2 -pre-RA-sched=linearize -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN32

declare double @foo(ptr)
declare double @bar(ptr)
declare double @llvm.ceil.f64(double)
declare double @llvm.pow.f64(double, double)
declare void @sink(ptr, double)
declare i64 @readnone_ptr(ptr) memory(none)

; ScheduleDAGLinearize must not nest an unchained libcall's call frame with an
; earlier call's call frame or an unglued dynamic alloca's call frame.
define void @libcall_between_calls(ptr %p) {
; CHECK-LABEL: libcall_between_calls:
; CHECK:       callq foo
; CHECK:       callq ceil
; CHECK:       callq sink
; LINUX64-LABEL: libcall_between_calls:
; LINUX64:       callq foo
; LINUX64:       callq ceil
; LINUX64:       callq sink
; WIN32-LABEL: _libcall_between_calls:
; WIN32:       calll _foo
; WIN32:       calll _ceil
; WIN32:       calll _sink
  %x = call double @foo(ptr %p)
  %y = call double @llvm.ceil.f64(double %x)
  call void @sink(ptr %p, double %y)
  ret void
}

define void @two_arg_libcall_from_calls(ptr %p) {
; CHECK-LABEL: two_arg_libcall_from_calls:
; CHECK:       callq foo
; CHECK:       callq bar
; CHECK:       callq pow
; CHECK:       callq sink
; LINUX64-LABEL: two_arg_libcall_from_calls:
; LINUX64:       callq foo
; LINUX64:       callq bar
; LINUX64:       callq pow
; LINUX64:       callq sink
; WIN32-LABEL: _two_arg_libcall_from_calls:
; WIN32:       calll _foo
; WIN32:       calll _bar
; WIN32:       calll _pow
; WIN32:       calll _sink
  %a = call double @foo(ptr %p)
  %b = call double @bar(ptr %p)
  %y = call double @llvm.pow.f64(double %a, double %b)
  call void @sink(ptr %p, double %y)
  ret void
}

; Dynamic alloca lowers to an unglued CALLSEQ_END whose interior CopyFromReg(SP)
; feeds an unchained libcall. The libcall's shadow space / stack setup must be
; scheduled strictly after the dynamic alloca completes.
define void @alloca_into_libcall_store(i32 %n, ptr %out) {
; WIN64-LABEL: alloca_into_libcall_store:
; WIN64:       callq __chkstk
; WIN64-NEXT:  subq %rax, %rsp
; WIN64:       subq $32, %rsp
; WIN64:       callq ceil
; WIN64-NEXT:  addq $32, %rsp
; LINUX64-LABEL: alloca_into_libcall_store:
; LINUX64:       callq ceil
; WIN32-LABEL: _alloca_into_libcall_store:
; WIN32:       calll __chkstk
; WIN32:       subl $8, %esp
; WIN32:       fstpl (%esp)
; WIN32-NEXT:  calll _ceil
  %buf = alloca i8, i32 %n
  %i = ptrtoint ptr %buf to i64
  %d = sitofp i64 %i to double
  %y = call double @llvm.ceil.f64(double %d)
  store double %y, ptr %out
  ret void
}

; Multiple sequential stores after dynamic alloca + unchained libcall form a
; DAG diamond in the unit graph; alloca must still close before ceil.
define void @alloca_into_libcall_multi_store(i32 %n, ptr %out1, ptr %out2) {
; WIN64-LABEL: alloca_into_libcall_multi_store:
; WIN64:       callq __chkstk
; WIN64-NEXT:  subq %rax, %rsp
; WIN64:       subq $32, %rsp
; WIN64:       callq ceil
; WIN64-NEXT:  addq $32, %rsp
; LINUX64-LABEL: alloca_into_libcall_multi_store:
; LINUX64:       callq ceil
; WIN32-LABEL: _alloca_into_libcall_multi_store:
; WIN32:       calll __chkstk
; WIN32:       calll _ceil
  %buf = alloca i8, i32 %n
  %i = ptrtoint ptr %buf to i64
  %d = sitofp i64 %i to double
  %y = call double @llvm.ceil.f64(double %d)
  store double %y, ptr %out1
  store i8 1, ptr %buf
  store ptr %buf, ptr %out2
  ret void
}

; Over-aligned dynamic alloca exposes an interior non-chain data node
; (AND(CopyFromReg(SP), -64)) to external users.
define void @aligned_alloca_into_libcall(i32 %n, ptr %out) {
; WIN64-LABEL: aligned_alloca_into_libcall:
; WIN64:       callq __chkstk
; WIN64:       andq $-64,
; WIN64:       subq $32, %rsp
; WIN64:       callq ceil
; WIN64-NEXT:  addq $32, %rsp
; LINUX64-LABEL: aligned_alloca_into_libcall:
; LINUX64:       andq $-64,
; LINUX64:       callq ceil
; WIN32-LABEL: _aligned_alloca_into_libcall:
; WIN32:       calll __chkstk
; WIN32:       andl $-64,
; WIN32:       calll _ceil
  %buf = alloca i8, i32 %n, align 64
  %i = ptrtoint ptr %buf to i64
  %d = sitofp i64 %i to double
  %y = call double @llvm.ceil.f64(double %d)
  store double %y, ptr %out
  ret void
}

; Direct unchained memory(none) call consuming an aligned dynamic alloca pointer.
define void @direct_readnone_alloca(i32 %n, ptr %out) {
; WIN64-LABEL: direct_readnone_alloca:
; WIN64:       callq __chkstk
; WIN64:       subq $32, %rsp
; WIN64:       callq readnone_ptr
; WIN64-NEXT:  addq $32, %rsp
; LINUX64-LABEL: direct_readnone_alloca:
; LINUX64:       callq readnone_ptr
; WIN32-LABEL: _direct_readnone_alloca:
; WIN32:       calll __chkstk
; WIN32:       calll _readnone_ptr
  %buf = alloca i8, i32 %n, align 32
  %h = call i64 @readnone_ptr(ptr %buf)
  store i64 %h, ptr %out
  ret void
}

; Chained alloca1 -> unchained ceil(alloca1) -> alloca2(size=ceil) -> pow.
define void @chained_alloca_through_libcall(i32 %n, ptr %out1, ptr %out2) {
; WIN64-LABEL: chained_alloca_through_libcall:
; WIN64:       callq __chkstk
; WIN64:       callq ceil
; WIN64:       callq __chkstk
; WIN64:       callq pow
; LINUX64-LABEL: chained_alloca_through_libcall:
; LINUX64:       callq ceil
; LINUX64:       callq pow
; WIN32-LABEL: _chained_alloca_through_libcall:
; WIN32:       calll __chkstk
; WIN32:       calll _ceil
; WIN32:       calll __chkstk
; WIN32:       calll _pow
  %a = alloca i8, i32 %n
  %ia = ptrtoint ptr %a to i64
  %da = sitofp i64 %ia to double
  %y = call double @llvm.ceil.f64(double %da)
  %m = fptosi double %y to i32
  %m2 = and i32 %m, 63
  %b = alloca i8, i32 %m2, align 32
  %ib = ptrtoint ptr %b to i64
  %db = sitofp i64 %ib to double
  %p = call double @llvm.pow.f64(double %da, double %db)
  store double %p, ptr %out1
  store ptr %b, ptr %out2
  ret void
}
