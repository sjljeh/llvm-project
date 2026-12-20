// RUN: %clang_cc1 -triple thumbv7a-pc-windows-msvc -fms-extensions -fms-compatibility -Werror=implicit-function-declaration -fsyntax-only -verify=arm %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility -Werror=implicit-function-declaration -fsyntax-only -verify=arm %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -Werror=implicit-function-declaration -fsyntax-only -verify=x64 %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility -x c++ -fsyntax-only -verify=cxx %s

#if defined(__arm__) || defined(__aarch64__)
unsigned int test_arm_clz(unsigned int x, unsigned long long y) {
  // cxx-warning@+2 {{implicitly declaring library function '_CountLeadingZeros'}}
  // cxx-note@+1 {{include the header <intrin.h>}}
  unsigned int a = _CountLeadingZeros(x);
  // cxx-warning@+2 {{implicitly declaring library function '_CountLeadingZeros64'}}
  // cxx-note@+1 {{include the header <intrin.h>}}
  unsigned int b = _CountLeadingZeros64(y);
  return a + b;
}
#endif

#if defined(__x86_64__)
unsigned char test_x64(unsigned long *p, unsigned long x) {
  _ReadWriteBarrier();
  return _BitScanForward(p, x);
}
#endif

// Standard CRT / stdlib.h builtins still require declarations even in C mode.
unsigned long test_stdlib_requires_decl(unsigned long x) {
  // arm-error@+3 {{call to undeclared library function '_byteswap_ulong'}}
  // x64-error@+2 {{call to undeclared library function '_byteswap_ulong'}}
  // cxx-error@+1 {{use of undeclared identifier '_byteswap_ulong'}}
  return _byteswap_ulong(x); // arm-note {{include the header <stdlib.h>}} x64-note {{include the header <stdlib.h>}}
}
