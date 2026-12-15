// RUN: %clang_cc1 -triple i686-pc-windows-msvc -target-cpu pentium4 \
// RUN:     -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:     -fdefault-calling-conv=stdcall -ffreestanding -fsyntax-only -verify \
// RUN:     -isystem %S/Inputs/include %s
// RUN: %clang_cc1 -x c++ -triple i686-pc-windows-msvc -target-cpu pentium4 \
// RUN:     -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:     -fdefault-calling-conv=stdcall -ffreestanding -fsyntax-only -verify \
// RUN:     -isystem %S/Inputs/include %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -target-cpu pentium4 \
// RUN:     -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:     -fdefault-calling-conv=vectorcall -ffreestanding -fsyntax-only -verify \
// RUN:     -isystem %S/Inputs/include %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -target-cpu x86-64 \
// RUN:     -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:     -fdefault-calling-conv=vectorcall -ffreestanding -fsyntax-only -verify \
// RUN:     -isystem %S/Inputs/include %s

// expected-no-diagnostics

#include <intrin.h>

void use_intrinsics(long *p, unsigned char *dst, const unsigned char *src) {
  (void)_bittest(p, 0);
  __movsb(dst, src, 4);
}
