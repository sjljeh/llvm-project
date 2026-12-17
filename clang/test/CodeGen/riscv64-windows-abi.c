// RUN: %clang_cc1 -triple riscv64-pc-windows-msvc -fms-extensions -fms-compatibility -emit-llvm -o - %s \
// RUN:   | FileCheck %s

// CHECK: target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-p:64:64-i64:64-i128:128-n32:64-S128"
// CHECK: target triple = "riscv64-pc-windows-msvc"

// Verify predefined macros and LLP64 data model.
#if !defined(_WIN32) || !defined(_WIN64) || (_M_RISCV64 != 100) || \
    !defined(__riscv) || (__riscv_xlen != 64)
#error "Missing required RISC-V64 Windows predefined macros"
#endif

_Static_assert(sizeof(long) == 4, "LLP64: long must be 4 bytes");
_Static_assert(sizeof(long long) == 8, "LLP64: long long must be 8 bytes");
_Static_assert(sizeof(void *) == 8, "LLP64: pointer must be 8 bytes");
_Static_assert(sizeof(long double) == 8, "LLP64: long double must be 8 bytes");
_Static_assert(sizeof(L'a') == 2, "Windows: wchar_t must be 2 bytes");
_Static_assert(sizeof(__builtin_va_list) == 8, "Windows: va_list must be char* (8 bytes)");
_Static_assert((char)-1 < 0, "Windows: char must be signed by default");

// Verify __ptr32 __sptr (AS 270), __ptr32 __uptr (AS 271), and __ptr64 (AS 272).
// CHECK-LABEL: define dso_local ptr @test_ptr32_sptr(ptr addrspace(270) noundef %p)
void *test_ptr32_sptr(void *__ptr32 __sptr p) {
  // CHECK: addrspacecast ptr addrspace(270) {{.*}} to ptr
  return p;
}

// CHECK-LABEL: define dso_local ptr @test_ptr32_uptr(ptr addrspace(271) noundef %p)
void *test_ptr32_uptr(void *__ptr32 __uptr p) {
  // CHECK: addrspacecast ptr addrspace(271) {{.*}} to ptr
  return p;
}

// 1-4 element HFA passed and returned directly in fa0..fa3.
struct HFA2F {
  float x, y;
};
struct HFA3F {
  float x, y, z;
};
struct HFA4F {
  float x, y, z, w;
};
struct HFA4D {
  double a, b, c, d;
};

// CHECK-LABEL: define dso_local [4 x float] @test_hfa4f([4 x float] %v.coerce)
struct HFA4F test_hfa4f(struct HFA4F v) {
  return v;
}

// CHECK-LABEL: define dso_local [4 x double] @test_hfa4d([4 x double] %v.coerce)
struct HFA4D test_hfa4d(struct HFA4D v) {
  return v;
}

// HFA overflow: always passed directly as [N x float/double] in IR (never
// padded/converted to integer GPRs or indirect pointer); backend assigns
// remaining FPRs consumed and places the entire HFA on the stack.
// CHECK-LABEL: define dso_local float @test_hfa3f_overflow(float noundef %a0, float noundef %a1, float noundef %a2, float noundef %a3, float noundef %a4, float noundef %a5, [3 x float] %v.coerce, float noundef %after)
float test_hfa3f_overflow(float a0, float a1, float a2, float a3, float a4,
                          float a5, struct HFA3F v, float after) {
  return a0 + v.x + v.y + v.z + after;
}

// CHECK-LABEL: define dso_local double @test_hfa_overflow(double noundef %a0, double noundef %a1, double noundef %a2, double noundef %a3, double noundef %a4, [4 x double] %v.coerce, double noundef %after)
double test_hfa_overflow(double a0, double a1, double a2, double a3, double a4,
                         struct HFA4D v, double after) {
  return a0 + v.a + v.d + after;
}

// CHECK-LABEL: define dso_local float @test_hfa2f_after_8_floats(float noundef %a0, float noundef %a1, float noundef %a2, float noundef %a3, float noundef %a4, float noundef %a5, float noundef %a6, float noundef %a7, [2 x float] %v.coerce)
float test_hfa2f_after_8_floats(float a0, float a1, float a2, float a3,
                                float a4, float a5, float a6, float a7,
                                struct HFA2F v) {
  return a0 + v.x + v.y;
}

// CHECK-LABEL: define dso_local float @test_hfa4f_after_7_ints_6_floats(i32 noundef signext %i0, i32 noundef signext %i1, i32 noundef signext %i2, i32 noundef signext %i3, i32 noundef signext %i4, i32 noundef signext %i5, i32 noundef signext %i6, float noundef %f0, float noundef %f1, float noundef %f2, float noundef %f3, float noundef %f4, float noundef %f5, [4 x float] %v.coerce, float noundef %after)
float test_hfa4f_after_7_ints_6_floats(int i0, int i1, int i2, int i3, int i4,
                                       int i5, int i6, float f0, float f1,
                                       float f2, float f3, float f4, float f5,
                                       struct HFA4F v, float after) {
  return (float)i0 + f0 + v.x + v.y + v.z + v.w + after;
}

// Mixed {int, float} must NOT use LP64D mixed GPR+FPR splitting on Windows.
struct MixedIF {
  int i;
  float f;
};

// CHECK-LABEL: define dso_local i64 @test_mixed_if(i64 %m.coerce)
struct MixedIF test_mixed_if(struct MixedIF m) {
  return m;
}

// Non-HFA aggregate > 16 bytes passes and returns indirectly.
struct Big24 {
  long long a, b, c;
};

// CHECK-LABEL: define dso_local void @test_big24(ptr dead_on_unwind noalias writable sret(%struct.Big24) align 8 %agg.result, ptr {{.*}}%b)
struct Big24 test_big24(struct Big24 b) {
  return b;
}

// 16-byte aligned __int128 (named and variadic va_arg with 16-byte alignment).
// CHECK-LABEL: define dso_local i128 @test_i128_named(i32 noundef signext %tag, i128 noundef %val)
__int128 test_i128_named(int tag, __int128 val) {
  return val + tag;
}

// CHECK-LABEL: define dso_local i128 @test_i128_vararg(i32 noundef signext %n, ...)
__int128 test_i128_vararg(int n, ...) {
  __builtin_va_list ap;
  __builtin_va_start(ap, n);
  // CHECK: getelementptr inbounds i8, ptr %argp.cur, i64 15
  // CHECK: call ptr @llvm.ptrmask.p0.i64(ptr {{.*}}, i64 -16)
  __int128 v = __builtin_va_arg(ap, __int128);
  __builtin_va_end(ap);
  return v;
}

// _setjmp routes to _setjmpex with llvm.sponentry.
int _setjmp(void *);
// CHECK-LABEL: define dso_local signext i32 @test_setjmp(ptr noundef %buf)
int test_setjmp(void *buf) {
  // CHECK: [[SP:%.*]] = call ptr @llvm.sponentry.p0()
  // CHECK: call i32 @_setjmpex(ptr {{.*}}, ptr [[SP]]) #[[RT_ATTR:[0-9]+]]
  return _setjmp(buf);
}

// __fastfail lowers to csrrwi x0, cycle, 1 (.word 0xC000D073) with code in a0.
// CHECK-LABEL: define dso_local void @test_fastfail(i32 noundef signext %code)
void test_fastfail(unsigned int code) {
  // CHECK: call void asm sideeffect ".word 0xC000D073", "{a0}"(i32 {{.*}}) #[[NORET_ATTR:[0-9]+]]
  __fastfail(code);
}

// __debugbreak lowers to llvm.debugtrap.
// CHECK-LABEL: define dso_local void @test_debugbreak()
void test_debugbreak(void) {
  // CHECK: call void @llvm.debugtrap()
  __debugbreak();
}

// MSVC bit, interlocked, barrier, and pause intrinsics.
unsigned char _BitScanForward(unsigned long *, unsigned long);
unsigned char _BitScanForward64(unsigned long *, unsigned long long);
unsigned char _BitScanReverse64(unsigned long *, unsigned long long);
unsigned char _bittest64(const long long *, long long);
long long _InterlockedExchangeAdd64(long long volatile *, long long);
void *_InterlockedCompareExchangePointer_nf(void *volatile *, void *, void *);
void _ReadWriteBarrier(void);
void __yield(void);
void _mm_prefetch(char const *, int);

// CHECK-LABEL: define dso_local zeroext i8 @test_msvc_intrins(
unsigned char test_msvc_intrins(unsigned long *idx, unsigned long long mask,
                                long long volatile *atomic_ptr,
                                void *volatile *ptr_atomic,
                                const char *prefetch_ptr) {
  // CHECK-DAG: call i64 @llvm.cttz.i64
  unsigned char r1 = _BitScanForward64(idx, mask);
  // CHECK-DAG: call i64 @llvm.ctlz.i64
  unsigned char r2 = _BitScanReverse64(idx, mask);
  // CHECK-DAG: atomicrmw add ptr
  (void)_InterlockedExchangeAdd64(atomic_ptr, 1);
  // CHECK-DAG: cmpxchg volatile ptr {{.*}} monotonic monotonic
  (void)_InterlockedCompareExchangePointer_nf(ptr_atomic, (void *)0, (void *)0);
  // CHECK-DAG: fence syncscope("singlethread") seq_cst
  _ReadWriteBarrier();
  // CHECK-DAG: call void @llvm.riscv.pause()
  __yield();
  // CHECK-DAG: call void @llvm.prefetch.p0(ptr {{.*}}, i32 0, i32 3, i32 1)
  _mm_prefetch(prefetch_ptr, 3);
  // CHECK-DAG: call void @llvm.prefetch.p0(ptr {{.*}}, i32 1, i32 3, i32 1)
  _mm_prefetch(prefetch_ptr, 7);
  return r1 ^ r2 ^ _bittest64((const long long *)atomic_ptr, 3);
}

// SEH __try / __except / __finally uses __C_specific_handler.
extern void may_fault(void);
extern void on_finally(void);

// CHECK-LABEL: define dso_local signext i32 @test_seh() #{{[0-9]+}} personality ptr @__C_specific_handler
int test_seh(void) {
  int res = 0;
  __try {
    __try {
      may_fault();
    } __finally {
      on_finally();
    }
  } __except (1) {
    res = -1;
  }
  return res;
}

// CHECK: attributes #[[RT_ATTR]] = { returns_twice }
// CHECK: attributes #[[NORET_ATTR]] = { noreturn }
