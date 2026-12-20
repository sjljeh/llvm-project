// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-compatibility -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=O0
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-compatibility -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=O2
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=O0
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=O2

double floor(double);

__inline double round(double x) { return floor(x + 0.5); }
__inline double fmin(double a, double b) { return a < b ? a : b; }
__inline double fmax(double a, double b) { return a > b ? a : b; }
__inline float fminf(float a, float b) { return a < b ? a : b; }
__inline float fmaxf(float a, float b) { return a > b ? a : b; }

// O0-NOT: llvm.round
// O0-NOT: llvm.minnum
// O0-NOT: llvm.maxnum
// O0-LABEL: define dso_local double @use_math(
// O0: call double @round(double {{.*}}) #[[NB:[0-9]+]]
// O0: call double @fmin(double {{.*}}, double {{.*}}) #[[NB]]
// O0: call double @fmax(double {{.*}}, double {{.*}}) #[[NB]]
// O0: call float @fminf(float {{.*}}, float {{.*}}) #[[NB]]
// O0: call float @fmaxf(float {{.*}}, float {{.*}}) #[[NB]]
// O0: define linkonce_odr dso_local double @round(
// O0: define linkonce_odr dso_local double @fmin(
// O0: define linkonce_odr dso_local double @fmax(
// O0: define linkonce_odr dso_local float @fminf(
// O0: define linkonce_odr dso_local float @fmaxf(

// O2-NOT: llvm.round
// O2-NOT: llvm.minnum
// O2-NOT: llvm.maxnum
// O2-NOT: declare {{.*}} @round(
// O2-NOT: declare {{.*}} @fmin(
// O2-NOT: declare {{.*}} @fmax(
// O2-NOT: declare {{.*}} @fminf(
// O2-NOT: declare {{.*}} @fmaxf(
// O2-LABEL: define dso_local double @use_math(
double use_math(double x, double y, float fx, float fy) {
  return round(x) + fmin(x, y) + fmax(x, y) + (double)fminf(fx, fy) +
         (double)fmaxf(fx, fy);
}
