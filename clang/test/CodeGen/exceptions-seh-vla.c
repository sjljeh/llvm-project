// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple thumbv7-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s

// Variably-modified types (typedefs, casts to VLA pointers, VLA pointer
// variables, and local VLAs) used inside SEH __finally and __except filters
// must capture their VLA size expressions and VLA pointers via
// llvm.localescape / llvm.localrecover without crashing or synthesizing bogus
// zero-initialized globals.

// CHECK-NOT: internal global

// CHECK-LABEL: define dso_local {{.*}}i32 @vm_typedef_finally(
// CHECK: %seh.vlasize = alloca
// CHECK: call void (...) @llvm.localescape(ptr %out, ptr %seh.vlasize)
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@vm_typedef_finally@@"
// CHECK: call ptr @llvm.localrecover(ptr @vm_typedef_finally, ptr %{{.*}}, i32 1)
// CHECK: load i{{(32|64)}}, ptr %{{.*}}
int vm_typedef_finally(int n) {
  typedef int Row[n];
  int out = 0;
  __try {
    out = 1;
  } __finally {
    out += (int)sizeof(Row);
  }
  return out;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @vm_typedef_filter(
// CHECK: %seh.vlasize = alloca
// CHECK: call void (...) @llvm.localescape(ptr %seh.vlasize{{.*}})
// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@vm_typedef_filter@@"
// CHECK: call ptr @llvm.localrecover(ptr @vm_typedef_filter, ptr %{{.*}}, i32 0)
int vm_typedef_filter(int n, volatile int *p) {
  typedef int Row[n];
  int out = 0;
  __try {
    out = *p;
  } __except ((int)sizeof(Row) > 0 ? 1 : 0) {
    out = 2;
  }
  return out;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @vla_cast_finally(
// CHECK: call void (...) @llvm.localescape(ptr %out, ptr %n.addr, ptr %buf.addr)
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@vla_cast_finally@@"
// CHECK: call ptr @llvm.localrecover(ptr @vla_cast_finally, ptr %{{.*}}, i32 1)
// CHECK: call ptr @llvm.localrecover(ptr @vla_cast_finally, ptr %{{.*}}, i32 2)
int vla_cast_finally(int n, int *buf) {
  int out = 0;
  __try {
    out = 1;
  } __finally {
    out += ((int (*)[n])buf)[1][0];
  }
  return out;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @vla_ptr_finally(
// CHECK: %seh.vlasize = alloca
// CHECK: call void (...) @llvm.localescape(ptr %out, ptr %p, ptr %seh.vlasize)
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@vla_ptr_finally@@"
// CHECK: call ptr @llvm.localrecover(ptr @vla_ptr_finally, ptr %{{.*}}, i32 1)
// CHECK: call ptr @llvm.localrecover(ptr @vla_ptr_finally, ptr %{{.*}}, i32 2)
int vla_ptr_finally(int n, int *buf) {
  int (*p)[n] = (int (*)[n])buf;
  int out = 0;
  __try {
    out = p[0][0];
  } __finally {
    out += p[1][0];
  }
  return out;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @vla_local_finally(
// CHECK: %vla.spill = alloca ptr
// CHECK: %seh.vlasize = alloca
// CHECK: call void (...) @llvm.localescape(ptr %out, ptr %vla.spill, ptr %seh.vlasize)
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@vla_local_finally@@"
// CHECK: call ptr @llvm.localrecover(ptr @vla_local_finally, ptr %{{.*}}, i32 1)
// CHECK: call ptr @llvm.localrecover(ptr @vla_local_finally, ptr %{{.*}}, i32 2)
int vla_local_finally(int n) {
  int a[n];
  a[0] = 7;
  int out = 0;
  __try {
    out = a[0];
  } __finally {
    out += a[0] + (int)sizeof(a);
  }
  return out;
}
