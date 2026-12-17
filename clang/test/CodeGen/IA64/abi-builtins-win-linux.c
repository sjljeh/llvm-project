// RUN: %clang_cc1 -triple ia64-pc-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck --check-prefix=WIN %s
// RUN: %clang_cc1 -triple ia64-unknown-linux-gnu -O2 -emit-llvm -o - %s | FileCheck --check-prefix=ELF %s

typedef struct { double a, b, c, d, e, f, g, h; } HFA8;
typedef struct { long long a, b, c, d; } Big32;
typedef struct { long long a, b, c, d, e; } Big40;

// WIN-LABEL: define dso_local [8 x double] @pass_hfa8([8 x double]
// ELF-LABEL: define dso_local [8 x double] @pass_hfa8([8 x double]
HFA8 pass_hfa8(HFA8 v) { return v; }

// WIN-LABEL: define dso_local [4 x i64] @ret_big32(
// ELF-LABEL: define dso_local [4 x i64] @ret_big32(
Big32 ret_big32(long long x) {
  Big32 r = { x, x + 1, x + 2, x + 3 };
  return r;
}

// WIN-LABEL: define dso_local void @ret_big40(ptr {{.*}}sret(%struct.Big40)
// ELF-LABEL: define dso_local void @ret_big40(ptr {{.*}}sret(%struct.Big40)
Big40 ret_big40(long long x) {
  Big40 r = { x, x + 1, x + 2, x + 3, x + 4 };
  return r;
}

// WIN-LABEL: define dso_local i64 @test_builtins(ptr noundef %p)
// WIN: call void @llvm.ia64.mf()
// WIN: call ptr @llvm.ia64.bsp()
// WIN: call i64 @llvm.ia64.fetchadd8.acq(ptr %p, i64 4)
// ELF-LABEL: define dso_local i64 @test_builtins(ptr noundef %p)
// ELF: call void @llvm.ia64.mf()
// ELF: call ptr @llvm.ia64.bsp()
// ELF: call i64 @llvm.ia64.fetchadd8.acq(ptr %p, i64 4)
unsigned long long test_builtins(volatile __INT64_TYPE__ *p) {
  __builtin_ia64_mf();
  unsigned long long bsp = (unsigned long long)__builtin_ia64_bsp();
  unsigned long long old = (unsigned long long)__builtin_ia64_fetchadd8_acq(p, 4);
  return bsp + old;
}

#ifdef _WIN64
// WIN-LABEL: define dso_local {{.*}}i64 @test_ms_builtins()
// WIN: call i64 @llvm.ia64.getreg(i32 3129)
// WIN: call void asm sideeffect "break.m 0x80003", "{r8}"(i32 7)
unsigned long long test_ms_builtins(void) {
  unsigned long long r = __getReg(3129);
  __fastfail(7);
  return r;
}

__INT64_TYPE__ _InterlockedCompare64Exchange128_acq(
    volatile __INT64_TYPE__ *, __INT64_TYPE__, __INT64_TYPE__, __INT64_TYPE__);
unsigned __INT64_TYPE__ _umul128(unsigned __INT64_TYPE__,
                                 unsigned __INT64_TYPE__,
                                 unsigned __INT64_TYPE__ *);

// WIN-LABEL: define dso_local {{.*}}i64 @test_kernel_builtins(
// WIN: call void @llvm.ia64.fci(ptr %p)
// WIN: call i64 @llvm.ia64.cmp8xchg16.acq(ptr %dst, i64 %hi, i64 %lo, i64 %cmp)
// WIN: call i64 @llvm.ia64.thash(i64 %cmp)
// WIN: call void @llvm.ia64.loadrs()
unsigned long long test_kernel_builtins(void *p, volatile __INT64_TYPE__ *dst,
                                        __INT64_TYPE__ hi, __INT64_TYPE__ lo,
                                        __INT64_TYPE__ cmp,
                                        unsigned __INT64_TYPE__ *prod_hi) {
  __fci((__INT64_TYPE__)p);
  __INT64_TYPE__ old = _InterlockedCompare64Exchange128_acq(dst, hi, lo, cmp);
  unsigned __INT64_TYPE__ h = __thash(cmp);
  __loadrs();
  unsigned __INT64_TYPE__ prod_lo = _umul128((unsigned __INT64_TYPE__)old, h, prod_hi);
  return prod_lo;
}
#endif
