// RUN: %clang_cc1 -triple thumbv7-windows-msvc -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple thumbv7-windows-msvc -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=COMPAT23

struct Float1 {
  float f;
};

struct Float2 {
  float a, b;
};

// Variadic 1-float HFA returns with `inreg` so ARM backend places it in s0.
// Under -fclang-abi-compat=23, preserve returning it coerced as i32 in r0.
// CHECK-LABEL: define dso_local arm_aapcs_vfpcc inreg %struct.Float1 @ret_float1_var(i32 noundef %x, ...)
// COMPAT23-LABEL: define dso_local arm_aapcs_vfpcc i32 @ret_float1_var(i32 noundef %x, ...)
struct Float1 ret_float1_var(int x, ...) {
  struct Float1 s = { (float)x };
  return s;
}

// Variadic scalar float returns without `inreg` (goes to r0 per AAPCS).
// CHECK-LABEL: define dso_local arm_aapcs_vfpcc float @ret_scalar_float_var(i32 noundef %x, ...)
float ret_scalar_float_var(int x, ...) {
  return (float)x;
}

// Variadic 2-float struct is returned indirectly via sret (not HFA in VFP).
// CHECK-LABEL: define dso_local arm_aapcs_vfpcc void @ret_float2_var(ptr dead_on_unwind noalias writable sret(%struct.Float2) align 4 %agg.result, i32 noundef %x, ...)
struct Float2 ret_float2_var(int x, ...) {
  struct Float2 s = { (float)x, 1.0f };
  return s;
}
