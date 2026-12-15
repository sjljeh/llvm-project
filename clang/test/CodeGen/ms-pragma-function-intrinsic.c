// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -x c++ -triple x86_64-pc-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,CXX

#ifdef __cplusplus
extern "C" {
#endif
typedef __SIZE_TYPE__ size_t;
void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
int memcmp(const void *, const void *, size_t);
unsigned int _rotl(unsigned int, int);
#ifdef __cplusplus
}
#endif

#pragma function(memset, memcpy, memcmp, _rotl)

// CHECK-LABEL: define dso_local void @test_fn_mode(
// CHECK: call ptr @memset(ptr {{.*}}, i32 noundef 0, i64 noundef 16) #[[NB:[0-9]+]]
// CHECK: call ptr @memcpy(ptr {{.*}}, ptr {{.*}}, i64 noundef 16) #[[NB]]
#ifdef __cplusplus
extern "C" {
#endif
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

#ifdef __cplusplus
// #pragma function(...) must also apply inside C++ lambdas at -O2.
// CXX-LABEL: define dso_local {{.*}}i32 @test_lambda_memcmp(
// CXX-NOT: llvm.bswap
// CXX: call {{.*}}i32 @memcmp(ptr {{.*}}, ptr {{.*}}, i64 noundef 4) #[[NB2]]
int test_lambda_memcmp(const char *a, const char *b) {
  auto lam = [&]() { return memcmp(a, b, 4); };
  return lam();
}

// CXX-LABEL: define dso_local void @test_lambda_memcpy(
// CXX: call ptr @memcpy(ptr {{.*}}, ptr {{.*}}, i64 noundef 8) #[[NB]]
void test_lambda_memcpy(void *d, const void *s) {
  auto lam = [&]() { memcpy(d, s, 8); };
  lam();
}

// File-scope non-generic and generic lambdas have null CurFuncDecl and must
// still honor #pragma function(...) for both target builtins and libcalls.
}
static auto file_scope_lam = [](void *d, const void *s, unsigned int v) {
  memcpy(d, s, 16);
  return _rotl(v, 3);
};
static auto file_scope_gen_lam = [](const auto *a, const auto *b) {
  return memcmp(a, b, 16);
};
extern "C" {

// CXX-LABEL: define dso_local {{.*}}i32 @test_file_scope_lambda(
// CXX-NOT: llvm.fshl
// CXX: call ptr @memcpy(ptr {{.*}}, ptr {{.*}}, i64 noundef 16) #[[NB]]
// CXX: call {{.*}}i32 @_rotl(i32 noundef %{{.*}}, i32 noundef 3) #[[NB]]
unsigned int test_file_scope_lambda(void *d, const void *s, unsigned int v) {
  return file_scope_lam(d, s, v);
}

// CXX-LABEL: define dso_local {{.*}}i32 @test_file_scope_generic_lambda(
// CXX-NOT: llvm.bswap
// CXX: call {{.*}}i32 @memcmp(ptr {{.*}}, ptr {{.*}}, i64 noundef 16) #[[NB2]]
int test_file_scope_generic_lambda(const char *a, const char *b) {
  return file_scope_gen_lam(a, b);
}
#endif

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
#ifdef __cplusplus
}
#endif

// CHECK: attributes #[[NB]] = { {{.*}}nobuiltin{{.*}} }
// CHECK: attributes #[[NB2]] = { {{.*}}nobuiltin{{.*}} }
