// REQUIRES: aarch64-registered-target
// RUN: %clang_cc1 -triple aarch64-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.33 -Werror -Wsystem-headers -O2 -S -o - %s | FileCheck %s --check-prefixes=CHECK,DEFAULT
// RUN: %clang_cc1 -triple aarch64-windows-msvc -target-feature +v8.3a -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.33 -Werror -Wsystem-headers -O2 -S -o - %s | FileCheck %s --check-prefixes=CHECK,V83
// RUN: %clang_cc1 -triple aarch64-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.33 -O2 -emit-obj -o /dev/null %s
// RUN: %clang_cc1 -triple aarch64-windows-msvc -target-feature +v8.3a -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.33 -O2 -emit-obj -o /dev/null %s
// Verify -S -> -c roundtrip does not break per-function target("lse") code
// (i.e. inline asm must not emit .arch_extension nolse/norcpc/nopauth).
// RUN: %clang_cc1 -triple aarch64-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.33 -O2 -S -o %t.s %s
// RUN: %clang -target aarch64-windows-msvc -c %t.s -o /dev/null

#include <arm64intr.h>

// CHECK-LABEL: test_sb:
// CHECK: .inst 0xd50330ff
void test_sb(void) { __sb(); }

// CHECK-LABEL: test_ldar:
// CHECK: ldarb
// CHECK: ldarh
// CHECK: ldar w
// CHECK: ldar x
unsigned __int64 test_ldar(const volatile unsigned __int8 *p8,
                           const volatile unsigned __int16 *p16,
                           const volatile unsigned __int32 *p32,
                           const volatile unsigned __int64 *p64) {
  return __ldar8(p8) + __ldar16(p16) + __ldar32(p32) + __ldar64(p64);
}

// CHECK-LABEL: test_ldapr:
// CHECK: ldaprb
// CHECK: ldaprh
// CHECK: ldapr w
// CHECK: ldapr x
unsigned __int64 test_ldapr(const volatile unsigned __int8 *p8,
                            const volatile unsigned __int16 *p16,
                            const volatile unsigned __int32 *p32,
                            const volatile unsigned __int64 *p64) {
  return __ldapr8(p8) + __ldapr16(p16) + __ldapr32(p32) + __ldapr64(p64);
}

// CHECK-LABEL: test_load_acquire:
// DEFAULT: ldarb
// DEFAULT: ldarh
// DEFAULT: ldar w
// DEFAULT: ldar x
// V83: ldaprb
// V83: ldaprh
// V83: ldapr w
// V83: ldapr x
unsigned __int64 test_load_acquire(const volatile unsigned __int8 *p8,
                                   const volatile unsigned __int16 *p16,
                                   const volatile unsigned __int32 *p32,
                                   const volatile unsigned __int64 *p64) {
  return __load_acquire8(p8) + __load_acquire16(p16) + __load_acquire32(p32) +
         __load_acquire64(p64);
}

// CHECK-LABEL: test_ldxr_stxr_clrex:
// CHECK: ldxrb
// CHECK: ldxrh
// CHECK: ldxr w
// CHECK: ldxr x
// CHECK: ldaxrb
// CHECK: ldaxrh
// CHECK: ldaxr w
// CHECK: ldaxr x
// CHECK: stxrb
// CHECK: stxrh
// CHECK: stxr w{{[0-9]+}}, w
// CHECK: stxr w{{[0-9]+}}, x
// CHECK: stlxrb
// CHECK: stlxrh
// CHECK: stlxr w{{[0-9]+}}, w
// CHECK: stlxr w{{[0-9]+}}, x
// CHECK: clrex
unsigned __int64 test_ldxr_stxr_clrex(volatile unsigned __int8 *p8,
                                      volatile unsigned __int16 *p16,
                                      volatile unsigned __int32 *p32,
                                      volatile unsigned __int64 *p64) {
  unsigned __int64 r = __ldxr8(p8) + __ldxr16(p16) + __ldxr32(p32) + __ldxr64(p64);
  r += __ldaxr8(p8) + __ldaxr16(p16) + __ldaxr32(p32) + __ldaxr64(p64);
  r += __stxr8(p8, 1) + __stxr16(p16, 2) + __stxr32(p32, 3) + __stxr64(p64, 4);
  r += __stlxr8(p8, 5) + __stlxr16(p16, 6) + __stlxr32(p32, 7) + __stlxr64(p64, 8);
  __clrex(0);
  return r;
}

// CHECK-LABEL: test_stlr:
// CHECK: stlrb
// CHECK: stlrh
// CHECK: stlr w
// CHECK: stlr x
void test_stlr(volatile unsigned __int8 *p8, volatile unsigned __int16 *p16,
               volatile unsigned __int32 *p32, volatile unsigned __int64 *p64) {
  __stlr8(p8, 1);
  __stlr16(p16, 2);
  __stlr32(p32, 3);
  __stlr64(p64, 4);
}

// CHECK-LABEL: test_ldtr_sttr:
// CHECK: ldtrb
// CHECK: ldtrh
// CHECK: ldtr w
// CHECK: ldtr x
// CHECK: ldtrsb
// CHECK: ldtrsh
// CHECK: ldtrsw
// CHECK: sttrb
// CHECK: sttrh
// CHECK: sttr w
// CHECK: sttr x
signed __int64 test_ldtr_sttr(volatile unsigned __int8 *p8,
                              volatile unsigned __int16 *p16,
                              volatile unsigned __int32 *p32,
                              volatile unsigned __int64 *p64,
                              const volatile __int8 *s8,
                              const volatile __int16 *s16,
                              const volatile __int32 *s32) {
  signed __int64 r = __ldtr8(p8) + __ldtr16(p16) + __ldtr32(p32) + __ldtr64(p64);
  r += __ldtrs8(s8) + __ldtrs16(s16) + __ldtrs32(s32);
  __sttr8(p8, 1);
  __sttr16(p16, 2);
  __sttr32(p32, 3);
  __sttr64(p64, 4);
  return r;
}

// CHECK-LABEL: test_swp:
// CHECK: swpb
// CHECK: swpah
// CHECK: swpl w
// CHECK: swpal x
unsigned __int64 test_swp(volatile unsigned __int8 *p8,
                          volatile unsigned __int16 *p16,
                          volatile unsigned __int32 *p32,
                          volatile unsigned __int64 *p64) {
  unsigned __int64 r = __swp8(p8, 1) + __swpa16(p16, 2) + __swpl32(p32, 3) +
                       __swpal64(p64, 4);
  r += __swpa8(p8, 1) + __swpl8(p8, 1) + __swpal8(p8, 1);
  r += __swp16(p16, 2) + __swpl16(p16, 2) + __swpal16(p16, 2);
  r += __swp32(p32, 3) + __swpa32(p32, 3) + __swpal32(p32, 3);
  r += __swp64(p64, 4) + __swpa64(p64, 4) + __swpl64(p64, 4);
  return r;
}

// CHECK-LABEL: test_cas:
// CHECK: casb
// CHECK: casah
// CHECK: casl w
// CHECK: casal x
unsigned __int64 test_cas(volatile unsigned __int8 *p8,
                          volatile unsigned __int16 *p16,
                          volatile unsigned __int32 *p32,
                          volatile unsigned __int64 *p64) {
  unsigned __int64 r = __cas8(p8, 0, 1) + __casa16(p16, 0, 2) +
                       __casl32(p32, 0, 3) + __casal64(p64, 0, 4);
  r += __casa8(p8, 0, 1) + __casl8(p8, 0, 1) + __casal8(p8, 0, 1);
  r += __cas16(p16, 0, 2) + __casl16(p16, 0, 2) + __casal16(p16, 0, 2);
  r += __cas32(p32, 0, 3) + __casa32(p32, 0, 3) + __casal32(p32, 0, 3);
  r += __cas64(p64, 0, 4) + __casa64(p64, 0, 4) + __casl64(p64, 0, 4);
  return r;
}

// CHECK-LABEL: test_xpaci:
// CHECK: xpaci
void *test_xpaci(void *p) { return __xpaci(p); }

// CHECK-LABEL: test_lse_after_swp:
// CHECK-NOT: .arch_extension nolse
// CHECK: swp
// CHECK: ldaddal
__attribute__((target("lse")))
unsigned int test_lse_after_swp(volatile unsigned int *p, unsigned int v) {
  unsigned int old = __swp32(p, v);
  return old + __atomic_fetch_add(p, 1, __ATOMIC_SEQ_CST);
}
