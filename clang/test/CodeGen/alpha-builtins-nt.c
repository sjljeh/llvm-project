// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -target-feature +taso -target-cpu ev67 -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -target-cpu ev67 -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -target-feature +taso -target-cpu ev67 -fms-extensions -O2 -S -o - %s | FileCheck %s --check-prefix=ASM
// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -target-cpu ev67 -fms-extensions -O2 -S -o - %s | FileCheck %s --check-prefix=ASM
// ASM-LABEL: get_teb:
// ASM:       call_pal 0xab
// ASM-LABEL: barriers_and_pal:
// ASM:       mb
// ASM:       wmb
// ASM:       trapb
// ASM:       excb
// ASM:       call_pal 134
// ASM:       call_pal 128
// ASM:       call_pal 129
// ASM:       call_pal 0xaa
// ASM:       call_pal 158
// ASM-LABEL: arch_ops:
// ASM:       rpcc $
// ASM:       amask $
// ASM:       implver $
// ASM:       minub8 $

struct _TEB;
void *_rdteb(void);
#pragma intrinsic(_rdteb)

long long _InterlockedIncrement64(long long volatile *);
long long _InterlockedExchangeAdd64(long long volatile *, long long);

// CHECK-LABEL: define dso_local ptr @get_teb()
// CHECK: call i64 @llvm.alpha.rdteb()
struct _TEB *get_teb(void) {
  return (struct _TEB *)_rdteb();
}

// CHECK-LABEL: define dso_local void @barriers_and_pal()
// CHECK: call void @llvm.alpha.mb()
// CHECK: call void @llvm.alpha.wmb()
// CHECK: call void @llvm.alpha.trapb()
// CHECK: call void @llvm.alpha.excb()
// CHECK: call void @llvm.alpha.callpal(i64 134)
// CHECK: call void @llvm.alpha.callpal(i64 128)
// CHECK: call void @llvm.alpha.callpal(i64 129)
// CHECK: call void @llvm.alpha.gentrap(i64 7)
// CHECK: call void @llvm.alpha.callpal(i64 158)
void barriers_and_pal(void) {
  __MB();
  __WMB();
  __TRAPB();
  __EXCB();
  __PAL_IMB();
  __PAL_BPT();
  __PAL_BUGCHK();
  __PAL_GENTRAP(7);
  __builtin_alpha_call_pal(0x9e);
}

// CHECK-LABEL: define dso_local i64 @arch_ops(i64 noundef %a, i64 noundef %b)
// CHECK: call i64 @llvm.alpha.rpcc()
// CHECK: call i64 @llvm.alpha.umulh(i64 %{{.*}}, i64 %{{.*}})
// CHECK: call i64 @llvm.alpha.amask(i64 %{{.*}})
// CHECK: call i64 @llvm.alpha.implver()
// CHECK: call i64 @llvm.alpha.minub8(i64 %{{.*}}, i64 %{{.*}})
unsigned long long arch_ops(unsigned long long a, unsigned long long b) {
  unsigned long long c = __RPCC();
  c += __umulh(a, b);
  c += __builtin_alpha_amask(a);
  c += __builtin_alpha_implver();
  c += __builtin_alpha_minub8(a, b);
  return c;
}

// CHECK-LABEL: define dso_local i64 @interlocked64(ptr noundef %p, i64 noundef %v)
// CHECK: atomicrmw add ptr %{{.*}}, i64 1 seq_cst
// CHECK: atomicrmw add ptr %{{.*}}, i64 %{{.*}} seq_cst
long long interlocked64(long long volatile *p, long long v) {
  long long r = _InterlockedIncrement64(p);
  return r + _InterlockedExchangeAdd64(p, v);
}
