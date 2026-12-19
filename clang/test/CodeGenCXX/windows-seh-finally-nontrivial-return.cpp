// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions -fblocks \
// RUN:   -fexceptions -fcxx-exceptions -Wno-jump-seh-finally \
// RUN:   -emit-llvm -O1 -disable-llvm-passes -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple i686-pc-windows-msvc -fms-extensions -fblocks \
// RUN:   -fexceptions -fcxx-exceptions -Wno-jump-seh-finally \
// RUN:   -emit-llvm -O1 -disable-llvm-passes -o - | FileCheck %s --check-prefix=X86

struct NonTrivial {
  int v;
  NonTrivial(int x);
  NonTrivial(const NonTrivial &o);
  ~NonTrivial();
};

void might_throw();

// Overriding a non-trivially destructible return object from inside
// __finally must destroy the previously constructed sret object before
// constructing the replacement, and must NOT destroy it on normal fall-through.
NonTrivial override_nontrivial_return_in_finally(int cond) {
  __try {
    return NonTrivial(1);
  } __finally {
    if (cond)
      return NonTrivial(2);
  }
}

// CHECK-LABEL: define dso_local void @"?override_nontrivial_return_in_finally@@YA?AUNonTrivial@@H@Z"(
// CHECK:       %seh.finally.retval.active = alloca i1, align 1
// CHECK:       call void (...) @llvm.localescape(ptr %cond.addr, ptr %seh.finally.bailout, ptr %result.ptr, ptr %seh.finally.retval.active)
// CHECK:       store {{(volatile )?}}i1 false, ptr %seh.finally.retval.active, align 1
// CHECK:       invoke noundef ptr @"??0NonTrivial@@QEAA@H@Z"(ptr {{.*}}%agg.result, i32 noundef 1)
// CHECK:       store volatile i1 true, ptr %seh.finally.retval.active, align 1
// CHECK:       invoke void @"?fin$0@0@override_nontrivial_return_in_finally@@"(
// CHECK:       cleanuppad within none []
// CHECK:       load {{(volatile )?}}i1, ptr %seh.finally.retval.active
// CHECK:       call void @"??1NonTrivial@@QEAA@XZ"(ptr {{.*}}%agg.result)
//
// CHECK-LABEL: define internal void @"?fin$0@0@override_nontrivial_return_in_finally@@"(
// CHECK:       %seh.finally.retval.active = call ptr @llvm.localrecover(ptr @"?override_nontrivial_return_in_finally@@YA?AUNonTrivial@@H@Z", ptr %frame_pointer, i32 3)
// CHECK:       if.then:
// CHECK:       %[[ACT:.*]] = load i1, ptr %seh.finally.retval.active, align 1
// CHECK:       br i1 %[[ACT]], label %[[DTOR:seh\.retval\.destroy.*]], label %[[DONE:seh\.retval\.done.*]]
// CHECK:       [[DTOR]]:
// CHECK-NEXT:  store i1 false, ptr %seh.finally.retval.active, align 1
// CHECK-NEXT:  call void @"??1NonTrivial@@QEAA@XZ"(ptr {{.*}}%agg.result)
// CHECK:       [[DONE]]:
// CHECK:       call noundef ptr @"??0NonTrivial@@QEAA@H@Z"(ptr {{.*}}%agg.result, i32 noundef 2)
// CHECK:       store i1 true, ptr %seh.finally.retval.active, align 1
// CHECK:       store i32 1, ptr %seh.finally.bailout, align 4
// CHECK:       if.end:
// CHECK-NEXT:  ret void

// X86-LABEL: define dso_local void @"?override_nontrivial_return_in_finally@@YA?AUNonTrivial@@H@Z"(
// X86:       %seh.finally.retval.active = alloca i1, align 1
// X86:       call void (...) @llvm.localescape(
// X86-LABEL: define internal void @"?fin$0@0@override_nontrivial_return_in_finally@@"(
// X86:       call x86_thiscallcc void @"??1NonTrivial@@QAE@XZ"(ptr {{.*}}%agg.result)
// X86:       call x86_thiscallcc noundef ptr @"??0NonTrivial@@QAE@H@Z"(ptr {{.*}}%agg.result, i32 noundef 2)

// Nested __finally aborting a non-trivially destructible return
// constructed in an enclosing __finally must destroy the aborted sret object
// before branching to the bailout target.
NonTrivial nested_finally_aborts_nontrivial_return(int cond) {
  __try {
    return NonTrivial(1);
  } __finally {
    __try {
      return NonTrivial(2);
    } __finally {
      if (cond)
        goto escape;
    }
  }
escape:
  return NonTrivial(3);
}

// CHECK-LABEL: define dso_local void @"?nested_finally_aborts_nontrivial_return@@YA?AUNonTrivial@@H@Z"(
// CHECK:       %seh.finally.retval.active = alloca i1, align 1
// CHECK:       seh.finally.bailout.case{{.*}}:
// CHECK:       load {{(volatile )?}}i1, ptr %seh.finally.retval.active, align 1
// CHECK:       invoke void @"??1NonTrivial@@QEAA@XZ"(ptr {{.*}}%agg.result)
// CHECK:       br label %escape
// CHECK-LABEL: define internal void @"?fin$0@0@nested_finally_aborts_nontrivial_return@@"(
// CHECK:       %seh.finally.retval.tmp = alloca %struct.NonTrivial, align 4
// CHECK:       %seh.finally.retval.tmp.active = alloca i1, align 1
// CHECK:       invoke noundef ptr @"??0NonTrivial@@QEAA@H@Z"(ptr {{.*}}%seh.finally.retval.tmp, i32 noundef 2)
// CHECK:       invoke void @"??1NonTrivial@@QEAA@XZ"(ptr {{.*}}%seh.finally.retval.tmp)
// CHECK:       seh.finally.bailout.exit:
// CHECK:       call void @"??1NonTrivial@@QEAA@XZ"(ptr {{.*}}%agg.result)
// CHECK:       invoke noundef ptr @"??0NonTrivial@@QEAA@AEBU0@@Z"(ptr {{.*}}%agg.result, ptr {{.*}}%seh.finally.retval.tmp)

// A __finally with no bailout statements that throws after __try
// constructed a non-trivially destructible return object must destroy it on EH
// unwind.
NonTrivial throwing_finally_after_nontrivial_return() {
  __try {
    return NonTrivial(1);
  } __finally {
    might_throw();
  }
}

// CHECK-LABEL: define dso_local void @"?throwing_finally_after_nontrivial_return@@YA?AUNonTrivial@@XZ"(
// CHECK:       %seh.finally.retval.active = alloca i1, align 1
// CHECK:       store {{(volatile )?}}i1 false, ptr %seh.finally.retval.active, align 1
// CHECK:       invoke noundef ptr @"??0NonTrivial@@QEAA@H@Z"(ptr {{.*}}%agg.result, i32 noundef 1)
// CHECK:       store volatile i1 true, ptr %seh.finally.retval.active, align 1
// CHECK:       cleanuppad within none []
// CHECK:       load {{(volatile )?}}i1, ptr %seh.finally.retval.active, align 1
// CHECK:       call void @"??1NonTrivial@@QEAA@XZ"(ptr {{.*}}%agg.result)

// A BlockExpr inside __finally inside a C++ lambda must capture the
// enclosing lambda's `this` pointer via SEHCaptureCollector.
int block_expr_in_finally_in_lambda(int a) {
  int x = a + 1;
  auto lam = [x]() {
    int res = 0;
    __try {
      res = 1;
    } __finally {
      int (^blk)(void) = ^int { return x; };
      res = blk();
    }
    return res;
  };
  return lam();
}

// Filter-nested __finally with only filter-escaping jumps must not allocate a
// dead bailout slot or emit __clang_seh_local_unwind_filter in the filter.
void filter_finally_no_dead_bailout(int cond) {
  __try {
    might_throw();
  } __except (({
    __try {
      might_throw();
    } __finally {
      if (cond)
        goto out;
    }
    1;
  })) {
  }
out:
  return;
}

// CHECK-LABEL: define internal noundef i32 @"?filt$0@0@filter_finally_no_dead_bailout@@"(
// CHECK-NOT:   seh.finally.bailout
// CHECK-NOT:   __clang_seh_local_unwind_filter
// CHECK:       ret i32 %{{.*}}
// CHECK-LABEL: define internal void @"?fin$0@0@filter_finally_no_dead_bailout@@"(
// CHECK:       unreachable
//
// CHECK-LABEL: define internal void @"?fin$0@0@?R<lambda_0>@?0??block_expr_in_finally_in_lambda@@YAHH@Z@"(
// CHECK:       %this.addr = call ptr @llvm.localrecover(ptr @"??R<lambda_0>@?0??block_expr_in_finally_in_lambda@@YAHH@Z@QEBA?A?<auto>@@XZ", ptr %frame_pointer, i32 0)
// CHECK:       %this = load ptr, ptr %this.addr, align 8
// CHECK:       %block.captured = getelementptr inbounds nuw i8, ptr %block, i64 32
// CHECK:       load i32, ptr %{{.*}}, align 4
// CHECK:       store i32 %{{.*}}, ptr %block.captured, align 8
