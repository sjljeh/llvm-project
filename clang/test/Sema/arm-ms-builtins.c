// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7-windows-msvc -fsyntax-only -verify %s

typedef __SIZE_TYPE__ size_t;
#include <intrin.h>

void test_sema(unsigned long long v64, int x) {
  _WriteStatusReg(x, 2, 1);  // expected-error {{argument value 2 is outside the valid range [0, 1]}}
  _WriteStatusReg(x, 0, 16); // expected-error {{argument value 16 is outside the valid range [0, 15]}}
  __swi(256);                // expected-error {{argument value 256 is outside the valid range [0, 255]}}
  __svc(256);                // expected-error {{argument value 256 is outside the valid range [0, 255]}}
  __trap(256);               // expected-error {{argument value 256 is outside the valid range [0, 255]}}
  __hvc(65536);              // expected-error {{argument value 65536 is outside the valid range [0, 65535]}}
  (void)_MoveFromCoprocessor64(16, 0, 0);    // expected-error {{argument value 16 is outside the valid range [0, 15]}}
  (void)_MoveFromCoprocessor64(15, 16, 0);   // expected-error {{argument value 16 is outside the valid range [0, 15]}}
  (void)_MoveFromCoprocessor64(15, 0, 16);   // expected-error {{argument value 16 is outside the valid range [0, 15]}}
  _MoveToCoprocessor64(v64, 16, 0, 0);       // expected-error {{argument value 16 is outside the valid range [0, 15]}}
  _MoveToCoprocessor64(v64, 15, 16, 0);      // expected-error {{argument value 16 is outside the valid range [0, 15]}}
  _MoveToCoprocessor64(v64, 15, 0, 16);      // expected-error {{argument value 16 is outside the valid range [0, 15]}}
}
