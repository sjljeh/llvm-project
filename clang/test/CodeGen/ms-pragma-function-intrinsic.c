// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck %s

typedef __SIZE_TYPE__ size_t;
void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
int memcmp(const void *, const void *, size_t);

#pragma function(memset, memcpy, memcmp)

// CHECK-LABEL: define dso_local void @test_fn_mode(
// CHECK: call ptr @memset(ptr {{.*}}, i32 noundef 0, i64 noundef 16) #[[NB:[0-9]+]]
// CHECK: call ptr @memcpy(ptr {{.*}}, ptr {{.*}}, i64 noundef 16) #[[NB]]
void test_fn_mode(void *dst, const void *src) {
  memset(dst, 0, 16);
  memcpy(dst, src, 16);
}

// #pragma function(memcmp) must emit call-site nobuiltin so -O2 does not expand
// memcmp(a, b, 8) into load/bswap/ucmp.
// CHECK-LABEL: define dso_local i32 @test_memcmp_fn(
// CHECK-NOT: llvm.bswap
// CHECK: call i32 @memcmp(ptr {{.*}}, ptr {{.*}}, i64 noundef 8) #[[NB2:[0-9]+]]
int test_memcmp_fn(const void *a, const void *b) {
  return memcmp(a, b, 8);
}

#pragma intrinsic(memset, memcpy)

// #pragma intrinsic re-enables builtin lowering after #pragma function.
// CHECK-LABEL: define dso_local void @test_intrin_mode(
// CHECK-NOT: call {{.*}}@memset
// CHECK-NOT: call {{.*}}@memcpy
// CHECK: ret void
void test_intrin_mode(void *dst, const void *src) {
  memset(dst, 0, 16);
  memcpy(dst, src, 16);
}

// CHECK: attributes #[[NB]] = { {{.*}}nobuiltin{{.*}} }
// CHECK: attributes #[[NB2]] = { {{.*}}nobuiltin{{.*}} }
