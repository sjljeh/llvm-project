// RUN: %clang_cc1 -triple thumbv7-windows-msvc -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple thumbv7-windows-msvc -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=ABI23

struct HFA2 {
  double a, b;
};

struct NonPodHFA {
  double a, b;
  NonPodHFA() = default;
  NonPodHFA(double x, double y) : a(x), b(y) {}
};

struct NonHFA {
  int a, b;
};

struct S {
  HFA2 get_hfa();
  HFA2 get_hfa_varargs(int, ...);
  NonHFA get_non_hfa();
};

HFA2 S::get_hfa() { return {1.0, 2.0}; }
// CHECK-LABEL: define dso_local arm_aapcs_vfpcc %struct.HFA2 @"?get_hfa@S@@QAA?AUHFA2@@XZ"(ptr noundef nonnull align 1 dereferenceable(1) %this)
// ABI23-LABEL: define dso_local arm_aapcs_vfpcc void @"?get_hfa@S@@QAA?AUHFA2@@XZ"(ptr noundef nonnull align 1 dereferenceable(1) %this, ptr dead_on_unwind noalias writable sret(%struct.HFA2) align 8 %agg.result)

HFA2 S::get_hfa_varargs(int, ...) { return {1.0, 2.0}; }
// CHECK-LABEL: define dso_local arm_aapcs_vfpcc void @"?get_hfa_varargs@S@@QAA?AUHFA2@@HZZ"(ptr noundef nonnull align 1 dereferenceable(1) %this, ptr dead_on_unwind noalias writable sret(%struct.HFA2) align 8 %agg.result, i32 noundef %0, ...)

NonHFA S::get_non_hfa() { return {1, 2}; }
// CHECK-LABEL: define dso_local arm_aapcs_vfpcc void @"?get_non_hfa@S@@QAA?AUNonHFA@@XZ"(ptr noundef nonnull align 1 dereferenceable(1) %this, ptr dead_on_unwind noalias writable sret(%struct.NonHFA) align 4 %agg.result)

NonPodHFA make_non_pod_hfa() { return NonPodHFA(1.0, 2.0); }
// CHECK-LABEL: define dso_local arm_aapcs_vfpcc %struct.NonPodHFA @"?make_non_pod_hfa@@YA?AUNonPodHFA@@XZ"()
