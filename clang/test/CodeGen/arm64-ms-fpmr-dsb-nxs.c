// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.53 \
// RUN:   -triple aarch64-pc-windows-msvc -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.53 \
// RUN:   -triple aarch64-pc-windows-msvc -fsyntax-only -verify -DTEST_BAD_RANGE %s

typedef __SIZE_TYPE__ size_t;
#include <arm64intr.h>
#include <intrin.h>

// CHECK-LABEL: define dso_local i64 @read_fpmr
// CHECK: call i64 @llvm.read_register.i64(metadata ![[FPMR:[0-9]+]])
unsigned __int64 read_fpmr(void) {
  return (unsigned __int64)_ReadStatusReg(ARM64_FPMR);
}

// CHECK-LABEL: define dso_local void @write_fpmr
// CHECK: call void @llvm.write_register.i64(metadata ![[FPMR]], i64
void write_fpmr(unsigned __int64 v) {
  _WriteStatusReg(ARM64_FPMR, (__int64)v);
}

// CHECK-LABEL: define dso_local void @test_dsb_nxs
// CHECK: call void asm sideeffect ".inst 0xd503323f", "~{memory}"()
// CHECK: call void asm sideeffect ".inst 0xd503363f", "~{memory}"()
// CHECK: call void asm sideeffect ".inst 0xd5033a3f", "~{memory}"()
// CHECK: call void asm sideeffect ".inst 0xd5033e3f", "~{memory}"()
// CHECK: call void @llvm.aarch64.dsb(i32 15)
void test_dsb_nxs(void) {
  __dsb(_ARM64_BARRIER_OSHNXS);
  __dsb(_ARM64_BARRIER_NSHNXS);
  __dsb(_ARM64_BARRIER_ISHNXS);
  __dsb(_ARM64_BARRIER_SYNXS);
  __dsb(_ARM64_BARRIER_SY);
}

// CHECK: ![[FPMR]] = !{!"3:3:4:4:2"}

#ifdef TEST_BAD_RANGE
void test_dsb_oob(void) {
  __dsb(20); // expected-error {{argument value 20 is outside the valid range [0, 19]}}
}
#endif
