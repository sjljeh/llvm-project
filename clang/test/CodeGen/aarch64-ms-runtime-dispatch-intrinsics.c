// REQUIRES: aarch64-registered-target
// RUN: split-file %s %t
// RUN: %clang_cc1 -triple aarch64-windows-msvc -target-feature +neon -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.33 -isystem %t/sys -O2 -S -o - %t/test.c \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-windows-msvc -target-feature +neon -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.33 -isystem %t/sys -O2 -emit-obj -o /dev/null %t/test.c
// Verify non-system-header callers still get diagnosed on missing target features.
// RUN: not %clang_cc1 -triple aarch64-windows-msvc -target-feature +neon -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.33 -O2 -emit-llvm -o /dev/null %t/user_err.c 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ERR

//--- sys/dispatch_intrinsics.h
#pragma once
#include <arm_acle.h>
#include <arm_neon.h>

static __inline__ __attribute__((__always_inline__, __target__("crc")))
unsigned int sys_crc32w(unsigned int acc, unsigned int val) {
  return __crc32w(acc, val);
}

static __inline__ __attribute__((__always_inline__, __target__("aes")))
uint8x16_t sys_vaese(uint8x16_t data, uint8x16_t key) {
  return vaeseq_u8(data, key);
}

static __inline__ __attribute__((__always_inline__, __target__("lse")))
int sys_lse_add(int *p, int v) {
  return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST);
}

//--- test.c
#include <dispatch_intrinsics.h>

// Callers without the optional feature dispatch cleanly to the feature-tagged
// system-header helpers (LLVM's inliner keeps the optional instructions
// isolated in the helpers rather than hoisting features into the caller).
// CHECK-LABEL: test_crc:
// CHECK:       b sys_crc32w
// CHECK:       ret
// CHECK-LABEL: sys_crc32w:
// CHECK-NOT:   ret
// CHECK:       crc32w
unsigned int test_crc(int has_crc, unsigned int a, unsigned int b) {
  if (has_crc)
    return sys_crc32w(a, b);
  return a ^ b;
}

// CHECK-LABEL: test_aes:
// CHECK:       b sys_vaese
// CHECK:       ret
// CHECK-LABEL: sys_vaese:
// CHECK-NOT:   ret
// CHECK:       aese
uint8x16_t test_aes(int has_aes, uint8x16_t a, uint8x16_t b) {
  if (has_aes)
    return sys_vaese(a, b);
  return a;
}

// CHECK-LABEL: test_lse:
// CHECK:       b sys_lse_add
// CHECK:       ret
// CHECK-LABEL: sys_lse_add:
// CHECK-NOT:   ret
// CHECK:       ldaddal
int test_lse(int has_lse, int *p, int v) {
  if (has_lse)
    return sys_lse_add(p, v);
  return *p;
}

//--- user_err.c
static __inline__ __attribute__((__always_inline__, __target__("crc")))
unsigned int user_crc32w(unsigned int acc, unsigned int val) {
  return __builtin_arm_crc32w(acc, val);
}

// ERR: error: always_inline function 'user_crc32w' requires target feature 'crc'
unsigned int bad_caller(unsigned int a, unsigned int b) {
  return user_crc32w(a, b);
}
