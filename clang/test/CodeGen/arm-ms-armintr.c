// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7-windows-msvc -O1 -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,NOVIRT
// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7-windows-msvc -target-feature +virtualization -O1 -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,VIRT
// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7-windows-msvc -DCHECK_ERRORS -fsyntax-only -verify %s

#include <armintr.h>

void test_cps(void) {
  // CHECK-LABEL: define dso_local arm_aapcs_vfpcc void @test_cps(
  // CHECK:         tail call void asm sideeffect "cpsid i", ""()
  // CHECK:         tail call void asm sideeffect "cpsie aif, #19", ""()
  // CHECK:         tail call void asm sideeffect "cps #16", ""()
  __cps(_ARM_CPS_DISABLE_INTERRUPTS, _ARM_CPS_INTERRUPT_FLAG_I, 0);
  __cps(_ARM_CPS_ENABLE_INTERRUPTS,
        _ARM_CPS_INTERRUPT_FLAG_A | _ARM_CPS_INTERRUPT_FLAG_I |
            _ARM_CPS_INTERRUPT_FLAG_F,
        19);
  __cps(0, 0, 16);
}

int test_banked(int v) {
  // CHECK-LABEL: define dso_local arm_aapcs_vfpcc i32 @test_banked(
  // NOVIRT:        tail call void asm sideeffect ".inst.w 4085285680", "{r0}"(i32 %v)
  // NOVIRT:        %[[R:.*]] = tail call i32 asm sideeffect ".inst.w 4091969568", "={r0}"()
  // VIRT:          tail call void asm sideeffect "msr sp_svc, $0", "r"(i32 %v)
  // VIRT:          %[[R:.*]] = tail call i32 asm sideeffect "mrs $0, lr_usr", "=r"()
  // CHECK:         ret i32 %[[R]]
  _WriteBankedReg(v, _ARM_BANKED_SP_SVC);
  return _ReadBankedReg(_ARM_BANKED_LR_USR);
}

unsigned int test_armintr_helpers(unsigned int a, unsigned int b) {
  // CHECK-LABEL: define dso_local arm_aapcs_vfpcc i32 @test_armintr_helpers(
  // CHECK:         call i32 @llvm.bitreverse.i32(
  // CHECK:         call {{.*}}i32 @llvm.ctlz.i32(
  // CHECK:         call i32 @llvm.bswap.i32(
  unsigned int r = _arm_rbit(a);
  r += _arm_clz(a);
  r += _arm_rev(a);
  r += _arm_rev16(a);
  r += (unsigned int)_arm_revsh((int)a);
  r += _arm_ubfx(a, 4, 8);
  r += (unsigned int)_arm_sbfx((int)a, 4, 8);
  r += _arm_bfc(a, 4, 8);
  r += _arm_bfi(a, b, 4, 8);
  return r;
}

#ifdef CHECK_ERRORS
int test_invalid_banked(int v) {
  _WriteBankedReg(v, 7); // expected-error {{invalid special register for builtin}}
  _WriteBankedReg(v, 64); // expected-error {{argument value 64 is outside the valid range [0, 63]}}
  return _ReadBankedReg(7) + _ReadBankedReg(15); // expected-error {{invalid special register for builtin}} expected-error {{invalid special register for builtin}}
}
#endif
