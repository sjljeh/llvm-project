// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7-windows-msvc -fsyntax-only -verify %s

#include <armintr.h>

void test_sema(int x) {
  __cps(4, 1, 0);               // expected-error {{argument value 4 is outside the valid range [0, 3]}}
  __cps(1, 8, 0);               // expected-error {{argument value 8 is outside the valid range [0, 7]}}
  __cps(1, 1, 32);              // expected-error {{argument value 32 is outside the valid range [0, 31]}}
  (void)_ReadBankedReg(64);     // expected-error {{argument value 64 is outside the valid range [0, 63]}}
  _WriteBankedReg(x, 64);       // expected-error {{argument value 64 is outside the valid range [0, 63]}}
  (void)_ReadBankedReg(7);      // expected-error {{invalid special register for builtin}}
  _WriteBankedReg(x, 15);       // expected-error {{invalid special register for builtin}}
}
