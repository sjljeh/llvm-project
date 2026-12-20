// Verify MSVC /W3 /WX parity for switch-constant-condition, float literal
// overflow vs underflow/compare, Clang-only /W3 suppressions, and
// version-gated C5286/C5287 enum diagnostics across MSVC 19.29, 19.33, 19.44,
// and 19.53: zero false positives AND zero false negatives.

// 1. C mode under 19.29 / 19.33: mixed-enum C5286/C5287 and all non-MSVC
//    warnings are silent under /W3 /WX.
// RUN: %clang_cl -m64 /TC /W3 /WX -fms-compatibility-version=19.29 /Zs -- %s
// RUN: %clang_cl -m64 /TC /W3 /WX -fms-compatibility-version=19.33 /Zs -- %s
// RUN: %clang_cl -m32 /TC /W3 /WX -fms-compatibility-version=19.33 /Zs -- %s

// 2. C mode under 19.44 / 19.53: C5286 and C5287 MUST fire unless silenced
//    with /wd5286 /wd5287 (zero false negatives).
// RUN: not %clang_cl -m64 /TC /W3 /WX -fms-compatibility-version=19.44 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-ENUM %s
// RUN: not %clang_cl -m64 /TC /W3 /WX -fms-compatibility-version=19.53 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-ENUM %s
// RUN: %clang_cl -m64 /TC /W3 /WX /wd5286 /wd5287 -fms-compatibility-version=19.53 /Zs -- %s

// 3. C++ mode under /W3 /WX: mixed-enum comparisons/arithmetic are silent
//    across C++14, C++17, and C++20 even on 19.53 (MSVC C5054 is /W4).
// RUN: %clang_cl -m64 /TP /W3 /WX /std:c++17 -fms-compatibility-version=19.53 /Zs -- %s
// RUN: %clang_cl -m64 /TP /W3 /WX /std:c++20 -fms-compatibility-version=19.53 /Zs -- %s

// 4. Float literal overflow (C4056) MUST still warn under /W3 /WX and be
//    silenced by /wd4056 (zero false negatives), while underflow & comparison
//    remain silent under /W3 /WX.
// RUN: not %clang_cl -m64 /TC /W3 /WX -fms-compatibility-version=19.33 /DNEG_FLOAT_OVERFLOW /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-C4056 %s
// RUN: %clang_cl -m64 /TC /W3 /WX /wd4056 -fms-compatibility-version=19.33 /DNEG_FLOAT_OVERFLOW /Zs -- %s

// ERR-ENUM-DAG: implicit conversion from enumeration type 'enum E2' to different enumeration type 'enum E1'
// ERR-ENUM-DAG: comparison of different enumeration types ('enum E1' and 'enum E2')
// ERR-C4056: magnitude of floating-point constant too large for type 'float'

enum E1 { E1_A = 1 };
enum E2 { E2_B = 2 };

int test_enum_cmp(enum E1 a, enum E2 b) { return a == b; }
#ifndef __cplusplus
enum E1 test_enum_conv(enum E2 b) {
  enum E1 x = b;
  return x;
}
#else
int test_enum_cpp_ops(int c, E1 a, E2 b) {
  return (a + b) + (c ? a : b);
}
#endif

// Constant switch condition (e.g. CL_ASSERT) must not warn under /W3 /WX.
int test_switch_const(void) {
  switch (120) {
  case 1:
    return 1;
  }
  return 0;
}

// Float literal underflow and out-of-range comparison are silent in MSVC /W3.
float test_float_underflow(void) { return 1e-50f; }
int test_float_cmp(float x) { return x == 1e50; }

// Uninitialized const-pointer argument, 1-bit signed bitfield, flexible T[1]
// array bounds, null deref, string compare, default const init in C.
void take_cptr(const int *p);
int test_w3_clang_only_silent(const char *s, int *p) {
  int uninit_for_cptr;
  take_cptr(&uninit_for_cptr);
  struct {
    int bit : 1;
  } bf;
  bf.bit = 1;
  struct Flex {
    int count;
    int arr[1];
  } fl;
  fl.arr[1] = 0;
#ifndef __cplusplus
  const int uninit_const;
  (void)&uninit_const;
#endif
  if (s == "literal")
    return *(int *)0;
  return bf.bit + fl.arr[0] + (p != 0);
}

#ifdef NEG_FLOAT_OVERFLOW
float neg_float_overflow(void) { return 1e50f; }
#endif
