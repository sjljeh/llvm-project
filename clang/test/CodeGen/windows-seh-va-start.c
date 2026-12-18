// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple thumbv7a-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s

// Calling va_start inside an outlined SEH __finally block or __except filter
// must initialize a root va_list slot in the variadic host function via
// llvm.va_start, escape it with llvm.localescape, and emit llvm.va_copy from
// the recovered host slot inside the outlined helper (never llvm.va_start in
// the non-variadic helper).

typedef __builtin_va_list va_list;
void may_fault(void);

// CHECK-LABEL: define dso_local {{.*}}i32 @va_in_finally(i32 noundef %a, ...)
// CHECK: %[[SLOT:seh\.valist[0-9]*]] = alloca ptr
// CHECK: call void (...) @llvm.localescape({{.*}}ptr %[[SLOT]]
// CHECK: call void @llvm.va_start.p0(ptr %[[SLOT]])
// CHECK: call {{.*}}void @"?fin$0@0@va_in_finally@@"
int va_in_finally(int a, ...) {
  int out = 0;
  __try {
    may_fault();
  } __finally {
    va_list ap;
    __builtin_va_start(ap, a);
    out = __builtin_va_arg(ap, int);
    __builtin_va_end(ap);
  }
  return out;
}

// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@va_in_finally@@"(i8 noundef {{.*}}%abnormal_termination, ptr noundef %frame_pointer)
// CHECK: %[[REC:seh\.valist[0-9]*]] = call ptr @llvm.localrecover(ptr @va_in_finally, ptr %frame_pointer, i32 {{[0-9]+}})
// CHECK-NOT: @llvm.va_start
// CHECK: call void @llvm.va_copy.p0(ptr %ap, ptr %[[REC]])
// CHECK: call void @llvm.va_end.p0(ptr %ap)

// CHECK-LABEL: define dso_local {{.*}}i32 @va_in_filter(i32 noundef %a, ...)
// CHECK: %[[FSLOT:seh\.valist[0-9]*]] = alloca ptr
// CHECK: call void (...) @llvm.localescape({{.*}}ptr %[[FSLOT]]
// CHECK: call void @llvm.va_start.p0(ptr %[[FSLOT]])
int va_in_filter(int a, ...) {
  __try {
    may_fault();
  } __except (({
    va_list ap;
    __builtin_va_start(ap, a);
    int v = __builtin_va_arg(ap, int);
    __builtin_va_end(ap);
    v;
  })) {
    return 1;
  }
  return 0;
}

// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@va_in_filter@@"(
// CHECK: %[[RFP:.*]] = call ptr @llvm.eh.recoverfp(ptr @va_in_filter,
// CHECK: %[[FREC:seh\.valist[0-9]*]] = call ptr @llvm.localrecover(ptr @va_in_filter, ptr %[[RFP]], i32 {{[0-9]+}})
// CHECK-NOT: @llvm.va_start
// CHECK: call void @llvm.va_copy.p0(ptr %ap, ptr %[[FREC]])

// CHECK-LABEL: define dso_local {{.*}}i32 @va_in_nested_finally(i32 noundef %a, ...)
// CHECK: %[[NSLOT:seh\.valist[0-9]*]] = alloca ptr
// CHECK: call void (...) @llvm.localescape({{.*}}ptr %[[NSLOT]]
// CHECK: call void @llvm.va_start.p0(ptr %[[NSLOT]])
int va_in_nested_finally(int a, ...) {
  int out = 0;
  __try {
    may_fault();
  } __finally {
    __try {
      may_fault();
    } __finally {
      va_list ap;
      __builtin_va_start(ap, a);
      out = __builtin_va_arg(ap, int);
      __builtin_va_end(ap);
    }
  }
  return out;
}

// Nested inner __finally must walk the parent frame_pointer chain and recover
// the root host's seh.valist slot via localrecover + va_copy.
// CHECK-LABEL: define internal {{.*}}void @"?fin$1@0@va_in_nested_finally@@"(
// CHECK: %[[OUTER_FP_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?fin$0@0@va_in_nested_finally@@", ptr %frame_pointer, i32 {{[0-9]+}})
// CHECK: %[[ROOT_FP:.*]] = load ptr, ptr %[[OUTER_FP_SLOT]]
// CHECK: %[[NREC:seh\.valist[0-9]*]] = call ptr @llvm.localrecover(ptr @va_in_nested_finally, ptr %[[ROOT_FP]], i32 {{[0-9]+}})
// CHECK-NOT: @llvm.va_start
// CHECK: call void @llvm.va_copy.p0(ptr %ap, ptr %[[NREC]])

// Host va_start inside an __except body remains a direct llvm.va_start.
// CHECK-LABEL: define dso_local {{.*}}i32 @va_in_except_body(i32 noundef %a, ...)
// CHECK-NOT: seh.valist
// CHECK: call void @llvm.va_start.p0(ptr %ap)
int va_in_except_body(int a, ...) {
  __try {
    may_fault();
  } __except (1) {
    va_list ap;
    __builtin_va_start(ap, a);
    int v = __builtin_va_arg(ap, int);
    __builtin_va_end(ap);
    return v;
  }
  return 0;
}
