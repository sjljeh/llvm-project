// RUN: %clang_cc1 -triple thumbv7-pc-windows-msvc -fms-volatile -O2 -emit-llvm -o - %s | FileCheck %s --check-prefix=MS
// RUN: %clang_cc1 -triple thumbv7-pc-windows-msvc -O2 -emit-llvm -o - %s | FileCheck %s --check-prefix=ISO

// Under /volatile:ms on Windows ARM32, 64-bit volatile loads/stores must emit
// plain volatile memory accesses paired with acquire/release fences (matching
// MSVC's ldrd/vldr + dmb ish and dmb ish + strd/vstr) rather than omitting
// barriers or emitting ldrexd/strexd loops.

unsigned long long v_ld64(volatile unsigned long long *p) {
  // MS-LABEL: define dso_local arm_aapcs_vfpcc i64 @v_ld64(
  // MS:         %[[V:.*]] = load volatile i64, ptr %p
  // MS-NEXT:    fence acquire
  // MS-NEXT:    ret i64 %[[V]]
  // ISO-LABEL: define dso_local arm_aapcs_vfpcc i64 @v_ld64(
  // ISO:         %[[V:.*]] = load volatile i64, ptr %p
  // ISO-NOT:     fence
  // ISO:         ret i64 %[[V]]
  return *p;
}

void v_st64(volatile unsigned long long *p, unsigned long long v) {
  // MS-LABEL: define dso_local arm_aapcs_vfpcc void @v_st64(
  // MS:         fence release
  // MS-NEXT:    store volatile i64 %v, ptr %p
  // MS-NEXT:    ret void
  // ISO-LABEL: define dso_local arm_aapcs_vfpcc void @v_st64(
  // ISO-NOT:     fence
  // ISO:         store volatile i64 %v, ptr %p
  *p = v;
}

double v_ld_dbl(volatile double *p) {
  // MS-LABEL: define dso_local arm_aapcs_vfpcc double @v_ld_dbl(
  // MS:         %[[V:.*]] = load volatile double, ptr %p
  // MS-NEXT:    fence acquire
  // MS-NEXT:    ret double %[[V]]
  return *p;
}

void v_st_dbl(volatile double *p, double v) {
  // MS-LABEL: define dso_local arm_aapcs_vfpcc void @v_st_dbl(
  // MS:         fence release
  // MS-NEXT:    store volatile double %v, ptr %p
  // MS-NEXT:    ret void
  *p = v;
}

struct S8 {
  int a, b;
};

struct S8 v_ld_s8(volatile struct S8 *p) {
  // MS-LABEL: define dso_local arm_aapcs_vfpcc void @v_ld_s8(
  // MS-NOT:     fence release
  // MS:         llvm.memcpy{{.*}}i1 true)
  // MS-NEXT:    fence acquire
  // MS-NOT:     fence
  // MS:         ret void
  return *p;
}

void v_st_s8(volatile struct S8 *p, struct S8 v) {
  // MS-LABEL: define dso_local arm_aapcs_vfpcc void @v_st_s8(
  // MS:         fence release
  // MS:         store volatile i32
  // MS-NOT:     fence
  // MS:         ret void
  *p = v;
}
