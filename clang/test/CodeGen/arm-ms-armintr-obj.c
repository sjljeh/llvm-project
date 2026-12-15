// REQUIRES: arm-registered-target
// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7a-pc-windows-msvc -O1 -emit-obj %s -o %t.obj
// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7a-pc-windows-msvc -O1 -S %s -o %t.s
// RUN: %clang -cc1as -triple thumbv7a-pc-windows-msvc -filetype obj %t.s -o %t.rt.obj
// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7a-pc-windows-msvc -target-feature +virtualization -O1 -emit-obj %s -o %t.virt.obj

#include <armintr.h>

int test_banked_obj(int v) {
  _WriteBankedReg(v, _ARM_BANKED_SP_USR);
  return _ReadBankedReg(_ARM_BANKED_SP_USR) + v;
}

int after_banked(int a, int b) {
  return a + b;
}
