// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -ffp-contract=fast -Wunknown-pragmas -Werror -emit-llvm -o - %s | FileCheck %s

#pragma fp_contract(off)
// CHECK-LABEL: define dso_local double @fpc_off(
// CHECK-NOT: llvm.fmuladd
// CHECK: %mul = fmul double
// CHECK: %add = fadd double %mul,
double fpc_off(double a, double b, double c) {
  return a * b + c;
}

#pragma fp_contract(on)
// CHECK-LABEL: define dso_local double @fpc_on(
// CHECK: call double @llvm.fmuladd.f64(
double fpc_on(double a, double b, double c) {
  return a * b + c;
}
