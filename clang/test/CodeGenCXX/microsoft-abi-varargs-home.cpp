// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -emit-llvm -o - %s | FileCheck %s --check-prefix=X64
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -emit-llvm -o - %s | FileCheck %s --check-prefix=X86
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -O2 -emit-llvm -o - %s | FileCheck %s --check-prefix=X64-O2
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -O2 -emit-llvm -o - %s | FileCheck %s --check-prefix=X86-O2

typedef char *my_va_list;
#define _MY_ADDRESSOF(v) (&reinterpret_cast<const char &>(v))
#if defined(__x86_64__)
#define _SLOT(n) ((sizeof(n) + sizeof(void *) - 1) & ~(sizeof(void *) - 1))
#else
#define _SLOT(n) ((sizeof(n) + sizeof(int) - 1) & ~(sizeof(int) - 1))
#endif
#define my_va_start(ap, v) ((void)((ap) = (my_va_list)_MY_ADDRESSOF(v) + _SLOT(v)))
#define my_va_arg(ap, t) (*(t *)(((ap) += _SLOT(t)) - _SLOT(t)))

struct SmallStruct { int a; int b; };
struct BigStruct { int a; int b; int c; };

// 1. Basic pointer-based va_start on 1st fixed param (C++ _ADDRESSOF).
// X64-LABEL: define dso_local noundef i32 @"?va_basic@@YAHPEBDZZ"(ptr noundef %fmt, ...)
// X64: %va_home = alloca ptr, align 8
// X64: call void @llvm.va_start.p0(ptr %va_home)
// X64: %va_home.ptr = load ptr, ptr %va_home, align 8
// X64: %fmt.va_home = getelementptr i8, ptr %va_home.ptr, i64 -8
// X64: store ptr %fmt, ptr %fmt.va_home, align 8
//
// X86-LABEL: define dso_local noundef i32 @"?va_basic@@YAHPBDZZ"(ptr noundef %fmt, ...)
// X86: %va_home = alloca ptr, align 4
// X86: call void @llvm.va_start.p0(ptr %va_home)
// X86: %va_home.ptr = load ptr, ptr %va_home, align 4
// X86: %fmt.va_home = getelementptr i8, ptr %va_home.ptr, i32 -4
// X86: store ptr %fmt, ptr %fmt.va_home, align 4
//
// X64-O2-LABEL: define dso_local noundef i32 @"?va_basic@@YAHPEBDZZ"(ptr noundef %fmt, ...)
// X64-O2-NOT: ret i32 poison
// X64-O2: call void @llvm.va_start.p0
// X64-O2: load i32, ptr
//
// X86-O2-LABEL: define dso_local noundef i32 @"?va_basic@@YAHPBDZZ"(ptr noundef %fmt, ...)
// X86-O2-NOT: ret i32 poison
// X86-O2: call void @llvm.va_start.p0
// X86-O2: load i32, ptr
int va_basic(const char *fmt, ...) {
  my_va_list ap;
  my_va_start(ap, fmt);
  int a = my_va_arg(ap, int);
  return a + (fmt != nullptr);
}

// 2. Taking address of an earlier fixed param homes it and all subsequent fixed params.
// X64-LABEL: define dso_local noundef i32 @"?va_early@@YAHHHZZ"(i32 noundef %a, i32 noundef %b, ...)
// X64: %a.va_home = getelementptr i8, ptr %va_home.ptr, i64 -16
// X64: %b.va_home = getelementptr i8, ptr %va_home.ptr, i64 -8
//
// X86-LABEL: define dso_local noundef i32 @"?va_early@@YAHHHZZ"(i32 noundef %a, i32 noundef %b, ...)
// X86: %a.va_home = getelementptr i8, ptr %va_home.ptr, i32 -8
// X86: %b.va_home = getelementptr i8, ptr %va_home.ptr, i32 -4
int va_early(int a, int b, ...) {
  my_va_list ap = (my_va_list)&a;
  int r0 = my_va_arg(ap, int);
  int r1 = my_va_arg(ap, int);
  int r2 = my_va_arg(ap, int);
  return r0 + r1 + r2;
}

// 3. SmallStruct (coerced i64 on Win64, Expand {i32, i32} on Win32).
// X64-LABEL: define dso_local noundef i32 @"?va_small_struct@@YAHUSmallStruct@@ZZ"(i64 %s.coerce, ...)
// X64: %s = getelementptr i8, ptr %va_home.ptr, i64 -8
// X64: store i64 %s.coerce, ptr %s, align 4
//
// X86-LABEL: define dso_local noundef i32 @"?va_small_struct@@YAHUSmallStruct@@ZZ"(i32 %s.0, i32 %s.1, ...)
// X86: %s = getelementptr i8, ptr %va_home.ptr, i32 -8
int va_small_struct(SmallStruct s, ...) {
  my_va_list ap;
  my_va_start(ap, s);
  return s.a + s.b + my_va_arg(ap, int);
}

// 4. BigStruct (Expand {i32, i32, i32} on Win32; indirect ptr on Win64).
// X86-LABEL: define dso_local noundef i32 @"?va_big_struct@@YAHUBigStruct@@ZZ"(i32 %s.0, i32 %s.1, i32 %s.2, ...)
// X86: %s = getelementptr i8, ptr %va_home.ptr, i32 -12
//
// X86-O2-LABEL: define dso_local noundef i32 @"?va_big_struct@@YAHUBigStruct@@ZZ"
// X86-O2-NOT: ret i32 poison
// X86-O2: call void @llvm.va_start.p0
int va_big_struct(BigStruct s, ...) {
  my_va_list ap;
  my_va_start(ap, s);
  return s.a + s.b + s.c + my_va_arg(ap, int);
}

// 5. Double fixed param (align capped to 4 on Win32, 8 on Win64).
// X64-LABEL: define dso_local noundef i32 @"?va_double@@YAHNZZ"(double noundef %d, ...)
// X64: %d.va_home = getelementptr i8, ptr %va_home.ptr, i64 -8
// X64: store double %d, ptr %d.va_home, align 8
//
// X86-LABEL: define dso_local noundef i32 @"?va_double@@YAHNZZ"(double noundef %d, ...)
// X86: %d.va_home = getelementptr i8, ptr %va_home.ptr, i32 -8
// X86: store double %d, ptr %d.va_home, align 4
int va_double(double d, ...) {
  my_va_list ap;
  my_va_start(ap, d);
  return (int)d + my_va_arg(ap, int);
}

// 6. Variadic stub that does NOT take address of any param: no va_start overhead.
// X64-LABEL: define dso_local noundef i32 @"?va_stub@@YAHPEBDZZ"(ptr noundef %fmt, ...)
// X64-NOT: llvm.va_start
// X64: ret i32 0
//
// X86-LABEL: define dso_local noundef i32 @"?va_stub@@YAHPBDZZ"(ptr noundef %fmt, ...)
// X86-NOT: llvm.va_start
// X86: ret i32 0
int va_stub(const char *fmt, ...) {
  return 0;
}

// 7. Non-variadic function taking address of param: untouched.
// X64-LABEL: define dso_local noundef ptr @"?non_va@@YAPEAHH@Z"(i32 noundef %x)
// X64-NOT: llvm.va_start
//
// X86-LABEL: define dso_local noundef ptr @"?non_va@@YAPAHH@Z"(i32 noundef %x)
// X86-NOT: llvm.va_start
int *non_va(int x) {
  static int *p;
  p = &x;
  return p;
}

#if defined(__x86_64__)
// 8. SysV ABI variadic function on Windows x64: must NOT use Win64 homing.
// X64-LABEL: define dso_local x86_64_sysvcc noundef ptr @"?sysv_va@@YAPEAXHZZ"(i32 noundef %x, ...)
// X64-NOT: llvm.va_start
__attribute__((sysv_abi)) void *sysv_va(int x, ...) {
  return &x;
}
#endif

// 9. AST walker completeness: member call, member operator, array decay,
// aggregate ref init, lambda init-capture ref, and lvalue pre-inc/assign.
struct WithMethods {
  int v;
  char buf[4];
  const void *addr() const { return this; }
  WithMethods &operator+=(int d) { v += d; return *this; }
  const int *operator+(const int &rhs) const { return &rhs; }
};
struct RefWrap { const int &r; };

// X64-LABEL: define dso_local noundef ptr @"?va_member_call@@YAPEBXUWithMethods@@ZZ"
// X64: call void @llvm.va_start.p0
// X86-LABEL: define dso_local noundef ptr @"?va_member_call@@YAPBXUWithMethods@@ZZ"
// X86: call void @llvm.va_start.p0
const void *va_member_call(WithMethods s, ...) { return s.addr(); }

// X64-LABEL: define dso_local noundef ptr @"?va_member_op_rhs@@YAPEBHUWithMethods@@HZZ"
// X64: call void @llvm.va_start.p0
const int *va_member_op_rhs(WithMethods s, int a, ...) { return s + a; }

// X64-LABEL: define dso_local noundef ptr @"?va_array_decay@@YAPEADUWithMethods@@ZZ"
// X64: call void @llvm.va_start.p0
char *va_array_decay(WithMethods s, ...) { return s.buf; }

// X64-LABEL: define dso_local noundef ptr @"?va_agg_ref@@YAPEBHHZZ"
// X64: call void @llvm.va_start.p0
const int *va_agg_ref(int a, ...) { RefWrap w{a}; return &w.r; }

// X64-LABEL: define dso_local noundef ptr @"?va_lambda_init_ref@@YAPEBHHZZ"
// X64: call void @llvm.va_start.p0
const int *va_lambda_init_ref(int a, ...) {
  auto fn = [&r = a]() { return &r; };
  return fn();
}

// X64-LABEL: define dso_local noundef ptr @"?va_lvalue_assign@@YAPEAHHZZ"
// X64: call void @llvm.va_start.p0
int *va_lvalue_assign(int a, ...) { return &(a = 5); }

// 10. Binding a const ref to a converted temporary does NOT take param's address.
// X64-LABEL: define dso_local noundef i64 @"?va_temp_ref@@YA_JHZZ"(i32 noundef %x, ...)
// X64-NOT: llvm.va_start
long long va_temp_ref(int x, ...) {
  const long long &r = x;
  return r;
}
