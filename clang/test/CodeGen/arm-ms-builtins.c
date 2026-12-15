// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7-windows-msvc -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,NO-VIRT
// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7-windows-msvc -target-feature +virtualization -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,VIRT
// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7-windows-msvc -DCHECK_ERRORS -fsyntax-only -verify %s

typedef __SIZE_TYPE__ size_t;
#include <intrin.h>

void test_write_status_reg(int v) {
  // CHECK-LABEL: define dso_local arm_aapcs_vfpcc void @test_write_status_reg(
  // CHECK:         call void asm sideeffect "msr cpsr_f, $0", "r"(i32 %{{.*}})
  // CHECK:         call void asm sideeffect "msr spsr_cxsf, $0", "r"(i32 %{{.*}})
  _WriteStatusReg(v, 0, 8);
  _WriteStatusReg(v, 1, 0);
}

void test_prefetchw(const void *p) {
  // CHECK-LABEL: define dso_local arm_aapcs_vfpcc void @test_prefetchw(
  // CHECK:         call void @llvm.prefetch.p0(ptr %{{.*}}, i32 1, i32 3, i32 1)
  __prefetchw(p);
}

unsigned __int64 test_rdpmccntr64(void) {
  // CHECK-LABEL: define dso_local arm_aapcs_vfpcc i64 @test_rdpmccntr64(
  // CHECK:         call { i32, i32 } asm sideeffect "udf #250", "={r0},={r1}"()
  return __rdpmccntr64();
}

unsigned int test_svc_hvc_trap(int a, int b) {
  // CHECK-LABEL: define dso_local arm_aapcs_vfpcc i32 @test_svc_hvc_trap(
  // CHECK:         call { i32, i32 } asm sideeffect "svc #1", "={r0},={r1},0,1,~{r2},~{r3},~{r12},~{lr},~{cc},~{memory}"(i32 %{{.*}}, i32 %{{.*}})
  // CHECK:         call i32 asm sideeffect "svc #2", "={r0},0,~{r1},~{r2},~{r3},~{r12},~{lr},~{cc},~{memory}"(i32 %{{.*}})
  // VIRT:          call i32 asm sideeffect "hvc #3", "={r0},~{r1},~{r2},~{r3},~{r12},~{lr},~{cc},~{memory}"()
  // NO-VIRT:       call i32 asm sideeffect ".inst.w 4158685187", "={r0},~{r1},~{r2},~{r3},~{r12},~{lr},~{cc},~{memory}"()
  // CHECK:         call i32 asm sideeffect "bkpt #4", "={r0},~{r1},~{r2},~{r3},~{r12},~{lr},~{cc},~{memory}"()
  unsigned int r = __svc(1, a, b);
  r += __swi(2, a);
  r += __hvc(3);
  r += (unsigned int)__trap(4);
  return r;
}

int test_sat(int a, int b) {
  // CHECK-LABEL: define dso_local arm_aapcs_vfpcc i32 @test_sat(
  // CHECK:         call i32 @llvm.arm.qadd(
  // CHECK:         call i32 @llvm.arm.qsub(
  // CHECK:         call i32 asm "qdadd $0, $1, $2", "=r,r,r"(
  // CHECK:         call i32 asm "qdsub $0, $1, $2", "=r,r,r"(
  int r = _AddSatInt(a, b);
  r += _SubSatInt(a, b);
  r += _DAddSatInt(a, b);
  r += _DSubSatInt(a, b);
  return r;
}

int test_isunordered(double a, double b, float fa, float fb) {
  // CHECK-LABEL: define dso_local arm_aapcs_vfpcc i32 @test_isunordered(
  // CHECK:         fcmp uno double
  // CHECK:         fcmp uno float
  return _isunordered(a, b) + _isunorderedf(fa, fb);
}

unsigned __int64 test_coproc64(unsigned __int64 v) {
  // CHECK-LABEL: define dso_local arm_aapcs_vfpcc i64 @test_coproc64(
  // CHECK:         call void @llvm.arm.mcrr(i32 15, i32 0, i32 %{{.*}}, i32 %{{.*}}, i32 14)
  // CHECK:         call { i32, i32 } @llvm.arm.mrrc(i32 15, i32 0, i32 14)
  _MoveToCoprocessor64(v, 15, 0, 14);
  return _MoveFromCoprocessor64(15, 0, 14);
}

#ifdef CHECK_ERRORS
struct S { int x, y; };
unsigned int test_svc_invalid(struct S s, int a) {
  unsigned int r = __svc(1, s); // expected-error {{operand of type 'struct S' where arithmetic or pointer type is required}}
  r += __hvc(1, s); // expected-error {{operand of type 'struct S' where arithmetic or pointer type is required}}
  r += __svc(1, a, a, a, a, a); // expected-error {{too many arguments to function call, expected at most 5, have 6}}
  return r;
}
#endif
