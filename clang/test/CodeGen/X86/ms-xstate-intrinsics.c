// RUN: %clang_cc1 -triple i686-pc-windows-msvc -ffreestanding \
// RUN:   -fms-extensions -fms-compatibility -fms-compatibility-version=19 \
// RUN:   -fdefault-calling-conv=stdcall -emit-llvm -o - %s | \
// RUN:   FileCheck %s --check-prefixes=CHECK,X86
// RUN: %clang_cc1 -x c++ -triple i686-pc-windows-msvc -ffreestanding \
// RUN:   -fms-extensions -fms-compatibility -fms-compatibility-version=19 \
// RUN:   -fdefault-calling-conv=stdcall -emit-llvm -o - %s | \
// RUN:   FileCheck %s --check-prefixes=CHECK,X86
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -ffreestanding \
// RUN:   -fms-extensions -fms-compatibility -fms-compatibility-version=19 \
// RUN:   -emit-llvm -o - %s | \
// RUN:   FileCheck %s --check-prefixes=CHECK,X64
// RUN: %clang_cc1 -x c++ -triple x86_64-pc-windows-msvc -ffreestanding \
// RUN:   -fms-extensions -fms-compatibility -fms-compatibility-version=19 \
// RUN:   -emit-llvm -o - %s | \
// RUN:   FileCheck %s --check-prefixes=CHECK,X64

typedef __SIZE_TYPE__ size_t;
#include <intrin.h>
#include <immintrin.h>

#ifdef __cplusplus
extern "C" {
#endif
// Verify these intrinsics are declared __cdecl even under -fdefault-calling-conv=stdcall.
void __cdecl _fxsave(void *);
void __cdecl _fxrstor(void const *);
void __cdecl _xsave(void *, unsigned __int64);
void __cdecl _xrstor(void const *, unsigned __int64);

// CHECK-LABEL: define{{.*}} void @test_fxstate(
// X86-SAME: #[[CALLER:[0-9]+]] {
// X86: call void @__clang_msvc_intrin_thunk_fxsave_fxsr_{{[0-9a-f]+}}(ptr
// X86: call void @__clang_msvc_intrin_thunk_fxrstor_fxsr_{{[0-9a-f]+}}(ptr
// X86-NOT: @llvm.x86.fxsave64
// X86-NOT: @llvm.x86.fxrstor64
// X64-SAME: #[[CALLER:[0-9]+]] {
// X64: call void @__clang_msvc_intrin_thunk_fxsave_fxsr_{{[0-9a-f]+}}(ptr
// X64: call void @__clang_msvc_intrin_thunk_fxrstor_fxsr_{{[0-9a-f]+}}(ptr
// X64: call void @__clang_msvc_intrin_thunk_fxsave64_fxsr_{{[0-9a-f]+}}(ptr
// X64: call void @__clang_msvc_intrin_thunk_fxrstor64_fxsr_{{[0-9a-f]+}}(ptr
// CHECK-NOT: asm
// CHECK: ret void
// CHECK-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_fxsave_fxsr_
// CHECK-SAME: #[[FXATTR:[0-9]+]] comdat {
// CHECK: call void @llvm.x86.fxsave(ptr %0)
// CHECK-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_fxrstor_fxsr_
// CHECK-SAME: #[[FXATTR]] comdat {
// CHECK: call void @llvm.x86.fxrstor(ptr %0)
// X64-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_fxsave64_fxsr_
// X64-SAME: #[[FXATTR]] comdat {
// X64: call void @llvm.x86.fxsave64(ptr %0)
// X64-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_fxrstor64_fxsr_
// X64-SAME: #[[FXATTR]] comdat {
// X64: call void @llvm.x86.fxrstor64(ptr %0)
void __cdecl test_fxstate(void *save, void const *restore) {
  _fxsave(save);
  _fxrstor(restore);
#ifdef __x86_64__
  _fxsave64(save);
  _fxrstor64(restore);
#endif
}

// CHECK-LABEL: define{{.*}} void @test_xsave(
// CHECK-SAME: #[[CALLER]] {
// CHECK: call void @__clang_msvc_intrin_thunk_xsave_xsave_{{[0-9a-f]+}}(
// CHECK: call void @__clang_msvc_intrin_thunk_xrstor_xsave_{{[0-9a-f]+}}(
// X86-NOT: @llvm.x86.xsave64
// X86-NOT: @llvm.x86.xrstor64
// X64: call void @__clang_msvc_intrin_thunk_xsave64_xsave_{{[0-9a-f]+}}(
// X64: call void @__clang_msvc_intrin_thunk_xrstor64_xsave_{{[0-9a-f]+}}(
// CHECK: call i64 @__clang_msvc_intrin_thunk_xgetbv_xsave_{{[0-9a-f]+}}(
// CHECK: call void @__clang_msvc_intrin_thunk_xsetbv_xsave_{{[0-9a-f]+}}(
// CHECK-NOT: asm
// CHECK: ret void
// CHECK-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xsave_xsave_
// CHECK-SAME: #[[XSAVEATTR:[0-9]+]] comdat {
// CHECK: call void @llvm.x86.xsave(ptr %0, i32 %1, i32 %2)
// CHECK-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xrstor_xsave_
// CHECK-SAME: #[[XSAVEATTR]] comdat {
// CHECK: call void @llvm.x86.xrstor(ptr %0, i32 %1, i32 %2)
// X64-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xsave64_xsave_
// X64-SAME: #[[XSAVEATTR]] comdat {
// X64: call void @llvm.x86.xsave64(ptr %0, i32 %1, i32 %2)
// X64-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xrstor64_xsave_
// X64-SAME: #[[XSAVEATTR]] comdat {
// X64: call void @llvm.x86.xrstor64(ptr %0, i32 %1, i32 %2)
// CHECK-LABEL: define linkonce_odr dso_local i64 @__clang_msvc_intrin_thunk_xgetbv_xsave_
// CHECK-SAME: #[[XSAVEATTR]] comdat {
// CHECK: call i64 @llvm.x86.xgetbv(i32 %0)
// CHECK-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xsetbv_xsave_
// CHECK-SAME: #[[XSAVEATTR]] comdat {
// CHECK: call void @llvm.x86.xsetbv(i32 %0, i32 %1, i32 %2)
void __cdecl test_xsave(void *save, void const *restore,
                        unsigned __int64 mask) {
  _xsave(save, mask);
  _xrstor(restore, mask);
#ifdef __x86_64__
  _xsave64(save, mask);
  _xrstor64(restore, mask);
#endif
  unsigned __int64 xcr0 = _xgetbv(_XCR_XFEATURE_ENABLED_MASK);
  _xsetbv(_XCR_XFEATURE_ENABLED_MASK, xcr0);
}

// CHECK-LABEL: define{{.*}} void @test_xsavec(
// CHECK-SAME: #[[CALLER]] {
// CHECK: call void @__clang_msvc_intrin_thunk_xsavec_xsavec_{{[0-9a-f]+}}(
// X86-NOT: @llvm.x86.xsavec64
// X64: call void @__clang_msvc_intrin_thunk_xsavec64_xsavec_{{[0-9a-f]+}}(
// CHECK-NOT: asm
// CHECK: ret void
// CHECK-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xsavec_xsavec_
// CHECK-SAME: #[[XSAVECATTR:[0-9]+]] comdat {
// CHECK: call void @llvm.x86.xsavec(ptr %0, i32 %1, i32 %2)
// X64-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xsavec64_xsavec_
// X64-SAME: #[[XSAVECATTR]] comdat {
// X64: call void @llvm.x86.xsavec64(ptr %0, i32 %1, i32 %2)
void __cdecl test_xsavec(void *save, unsigned __int64 mask) {
  _xsavec(save, mask);
#ifdef __x86_64__
  _xsavec64(save, mask);
#endif
}

// CHECK-LABEL: define{{.*}} void @test_xsaveopt(
// CHECK-SAME: #[[CALLER]] {
// CHECK: call void @__clang_msvc_intrin_thunk_xsaveopt_xsaveopt_{{[0-9a-f]+}}(
// X86-NOT: @llvm.x86.xsaveopt64
// X64: call void @__clang_msvc_intrin_thunk_xsaveopt64_xsaveopt_{{[0-9a-f]+}}(
// CHECK-NOT: asm
// CHECK: ret void
// CHECK-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xsaveopt_xsaveopt_
// CHECK-SAME: #[[XSAVEOPTATTR:[0-9]+]] comdat {
// CHECK: call void @llvm.x86.xsaveopt(ptr %0, i32 %1, i32 %2)
// X64-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xsaveopt64_xsaveopt_
// X64-SAME: #[[XSAVEOPTATTR]] comdat {
// X64: call void @llvm.x86.xsaveopt64(ptr %0, i32 %1, i32 %2)
void __cdecl test_xsaveopt(void *save, unsigned __int64 mask) {
  _xsaveopt(save, mask);
#ifdef __x86_64__
  _xsaveopt64(save, mask);
#endif
}

// CHECK-LABEL: define{{.*}} void @test_xsaves(
// CHECK-SAME: #[[CALLER]] {
// CHECK: call void @__clang_msvc_intrin_thunk_xsaves_xsaves_{{[0-9a-f]+}}(
// CHECK: call void @__clang_msvc_intrin_thunk_xrstors_xsaves_{{[0-9a-f]+}}(
// X86-NOT: @llvm.x86.xsaves64
// X86-NOT: @llvm.x86.xrstors64
// X64: call void @__clang_msvc_intrin_thunk_xsaves64_xsaves_{{[0-9a-f]+}}(
// X64: call void @__clang_msvc_intrin_thunk_xrstors64_xsaves_{{[0-9a-f]+}}(
// CHECK-NOT: asm
// CHECK: ret void
// CHECK-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xsaves_xsaves_
// CHECK-SAME: #[[XSAVESATTR:[0-9]+]] comdat {
// CHECK: call void @llvm.x86.xsaves(ptr %0, i32 %1, i32 %2)
// CHECK-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xrstors_xsaves_
// CHECK-SAME: #[[XSAVESATTR]] comdat {
// CHECK: call void @llvm.x86.xrstors(ptr %0, i32 %1, i32 %2)
// X64-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xsaves64_xsaves_
// X64-SAME: #[[XSAVESATTR]] comdat {
// X64: call void @llvm.x86.xsaves64(ptr %0, i32 %1, i32 %2)
// X64-LABEL: define linkonce_odr dso_local void @__clang_msvc_intrin_thunk_xrstors64_xsaves_
// X64-SAME: #[[XSAVESATTR]] comdat {
// X64: call void @llvm.x86.xrstors64(ptr %0, i32 %1, i32 %2)
void __cdecl test_xsaves(void *save, void const *restore,
                         unsigned __int64 mask) {
  _xsaves(save, mask);
  _xrstors(restore, mask);
#ifdef __x86_64__
  _xsaves64(save, mask);
  _xrstors64(restore, mask);
#endif
}

#ifdef __x86_64__
// X64-LABEL: define{{.*}} i32 @test_rdrand64(
// X64-SAME: #[[CALLER]] {
// X64: call i32 @__clang_msvc_intrin_thunk_rdrand64_step_rdrnd_{{[0-9a-f]+}}(ptr
// X64: ret i32
// X64-LABEL: define linkonce_odr dso_local i32 @__clang_msvc_intrin_thunk_rdrand64_step_rdrnd_
// X64-SAME: #[[RDRANDATTR:[0-9]+]] comdat {
// X64: call { i64, i32 } @llvm.x86.rdrand.64()
// X64: store i64
// X64: ret i32
int __cdecl test_rdrand64(unsigned __int64 *value) {
  return _rdrand64_step(value);
}

// X64-LABEL: define{{.*}} i32 @test_rdseed64(
// X64-SAME: #[[CALLER]] {
// X64: call i32 @__clang_msvc_intrin_thunk_rdseed64_step_rdseed_{{[0-9a-f]+}}(ptr
// X64: ret i32
// X64-LABEL: define linkonce_odr dso_local i32 @__clang_msvc_intrin_thunk_rdseed64_step_rdseed_
// X64-SAME: #[[RDSEEDATTR:[0-9]+]] comdat {
// X64: call { i64, i32 } @llvm.x86.rdseed.64()
// X64: store i64
// X64: ret i32
int __cdecl test_rdseed64(unsigned __int64 *value) {
  return _rdseed64_step(value);
}

// Calling _InterlockedCompareExchange128 must NOT hoist +cx16 onto the caller
// (which would miscompile unguarded 128-bit atomics in the same function).
// X64-LABEL: define{{.*}} i8 @test_cx16(
// X64-SAME: #[[CALLER]] {
// X64-NOT: cmpxchg
// X64: call i8 @__clang_msvc_intrin_thunk_InterlockedCompareExchange128_cx16_{{[0-9a-f]+}}(ptr {{.*}}, i64 {{.*}}, i64 {{.*}}, ptr {{.*}})
// X64: ret i8
// X64-LABEL: define linkonce_odr dso_local i8 @__clang_msvc_intrin_thunk_InterlockedCompareExchange128_cx16_
// X64-SAME: #[[CX16ATTR:[0-9]+]] comdat {
// X64: cmpxchg volatile ptr
// X64: ret i8
unsigned char __cdecl test_cx16(__int64 volatile *destination,
                                __int64 exchange_high, __int64 exchange_low,
                                __int64 *comparand) {
  return _InterlockedCompareExchange128(destination, exchange_high,
                                        exchange_low, comparand);
}

// Verify an unguarded 128-bit atomic in the same function as a CPUID-guarded
// _InterlockedCompareExchange128 stays in a caller without +cx16.
// X64-LABEL: define{{.*}} i32 @test_cx16_no_hoist_with_atomic128(
// X64-SAME: #[[CALLER]] {
// X64: call i8 @__clang_msvc_intrin_thunk_InterlockedCompareExchange128_cx16_{{[0-9a-f]+}}(
int __cdecl test_cx16_no_hoist_with_atomic128(int has_cx16,
                                              __int64 volatile *p,
                                              __int128 *a, __int128 *exp,
                                              __int128 des) {
  int r = __atomic_compare_exchange_n(a, exp, des, 0, __ATOMIC_SEQ_CST,
                                      __ATOMIC_SEQ_CST);
  if (has_cx16) {
    __int64 cmp[2] = {0, 0};
    _InterlockedCompareExchange128(p, 1, 2, cmp);
  }
  return r;
}

// When caller already has +cx16, lower inline without a thunk.
// X64-LABEL: define{{.*}} i8 @test_cx16_inline(
// X64-NOT: __clang_msvc_intrin_thunk_
// X64: cmpxchg volatile ptr
// X64: ret i8
__attribute__((target("cx16")))
unsigned char __cdecl test_cx16_inline(__int64 volatile *destination,
                                       __int64 exchange_high,
                                       __int64 exchange_low,
                                       __int64 *comparand) {
  return _InterlockedCompareExchange128(destination, exchange_high,
                                        exchange_low, comparand);
}
#endif

// CHECK-LABEL: define{{.*}} void @test_inbytestring(
// X64: zext i32 %{{.*}} to i64
// X64: call { ptr, i64 } asm sideeffect "rep insb", "={di},={cx},{dx},0,1,~{memory},~{dirflag},~{fpsr},~{flags}"(i16 %{{.*}}, ptr %{{.*}}, i64 %{{.*}})
// X86: call { ptr, i32 } asm sideeffect "rep insb", "={di},={cx},{dx},0,1,~{memory},~{dirflag},~{fpsr},~{flags}"(i16 %{{.*}}, ptr %{{.*}}, i32 %{{.*}})
// CHECK: ret void
void __cdecl test_inbytestring(unsigned short port, unsigned char *buf,
                               unsigned long count) {
  __inbytestring(port, buf, count);
}

// CHECK-LABEL: define{{.*}} void @test_outbytestring(
// X64: zext i32 %{{.*}} to i64
// X64: call { ptr, i64 } asm sideeffect "rep outsb", "={si},={cx},{dx},0,1,~{memory},~{dirflag},~{fpsr},~{flags}"(i16 %{{.*}}, ptr %{{.*}}, i64 %{{.*}})
// X86: call { ptr, i32 } asm sideeffect "xchg $(%esi, $0$|$0, esi$)\0Arep outsb\0Axchg $(%esi, $0$|$0, esi$)", "=r,={cx},{dx},0,1,~{memory},~{dirflag},~{fpsr},~{flags}"(i16 %{{.*}}, ptr %{{.*}}, i32 %{{.*}})
// CHECK: ret void
void __cdecl test_outbytestring(unsigned short port, unsigned char *buf,
                                unsigned long count) {
  __outbytestring(port, buf, count);
}

// CHECK-LABEL: define{{.*}} void @test_movsb(
// X86: call { ptr, ptr, i32 } asm sideeffect "xchg $(%esi, $1$|$1, esi$)\0Arep movsb\0Axchg $(%esi, $1$|$1, esi$)", "={di},=r,={cx},0,1,2,~{memory},~{dirflag},~{fpsr},~{flags}"(ptr %{{.*}}, ptr %{{.*}}, i32 %{{.*}})
// X64: call { ptr, ptr, i64 } asm sideeffect "rep movsb", "={di},={si},={cx},0,1,2,~{memory},~{dirflag},~{fpsr},~{flags}"(ptr %{{.*}}, ptr %{{.*}}, i64 %{{.*}})
// CHECK: ret void
void __cdecl test_movsb(unsigned char *dst, unsigned char const *src,
                        size_t count) {
  __movsb(dst, src, count);
}

#ifdef __cplusplus
}
#endif

// CHECK: attributes #[[CALLER]] =
// CHECK-NOT: +xsave
// CHECK-NOT: +rdrnd
// CHECK-NOT: +rdseed
// CHECK-NOT: +cx16
// CHECK: attributes #[[FXATTR]] = { noinline nounwind {{.*"target-features"="[^"]*\+fxsr[^"]*".*}}
// CHECK: attributes #[[XSAVEATTR]] = { noinline nounwind {{.*"target-features"="[^"]*\+xsave[^"]*".*}}
// CHECK: attributes #[[XSAVECATTR]] = { noinline nounwind {{.*"target-features"="[^"]*\+xsavec[^"]*".*}}
// CHECK: attributes #[[XSAVEOPTATTR]] = { noinline nounwind {{.*"target-features"="[^"]*\+xsaveopt[^"]*".*}}
// CHECK: attributes #[[XSAVESATTR]] = { noinline nounwind {{.*"target-features"="[^"]*\+xsaves[^"]*".*}}
// X64: attributes #[[RDRANDATTR]] = { noinline nounwind {{.*"target-features"="[^"]*\+rdrnd[^"]*".*}}
// X64: attributes #[[RDSEEDATTR]] = { noinline nounwind {{.*"target-features"="[^"]*\+rdseed[^"]*".*}}
// X64: attributes #[[CX16ATTR]] = { noinline nounwind {{.*"target-features"="[^"]*\+cx16[^"]*".*}}
