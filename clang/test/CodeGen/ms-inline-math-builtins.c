// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-compatibility -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=O0 --implicit-check-not="llvm.round" --implicit-check-not="llvm.minnum" --implicit-check-not="llvm.maxnum"
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-compatibility -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=O2 --implicit-check-not="llvm.round" --implicit-check-not="llvm.minnum" --implicit-check-not="llvm.maxnum" --implicit-check-not="@round(" --implicit-check-not="@fmin(" --implicit-check-not="@fmax(" --implicit-check-not="@fminf(" --implicit-check-not="@fmaxf("
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=O0 --implicit-check-not="llvm.round" --implicit-check-not="llvm.minnum" --implicit-check-not="llvm.maxnum"
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=O2 --implicit-check-not="llvm.round" --implicit-check-not="llvm.minnum" --implicit-check-not="llvm.maxnum" --implicit-check-not="@round(" --implicit-check-not="@fmin(" --implicit-check-not="@fmax(" --implicit-check-not="@fminf(" --implicit-check-not="@fmaxf("

double floor(double);

__inline double round(double x) { return floor(x + 0.5); }
__inline double fmin(double a, double b) { return a < b ? a : b; }
__inline double fmax(double a, double b) { return a > b ? a : b; }
__inline float fminf(float a, float b) { return a < b ? a : b; }
__inline float fmaxf(float a, float b) { return a > b ? a : b; }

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
// O0: attributes #[[NB]] = { {{.*}}nobuiltin{{.*}} }

// O2-LABEL: define dso_local double @use_math(
// O2: call double @llvm.floor.f64(
// O2: ret double
double use_math(double x, double y, float fx, float fy) {
  return round(x) + fmin(x, y) + fmax(x, y) + (double)fminf(fx, fy) +
         (double)fmaxf(fx, fy);
}
