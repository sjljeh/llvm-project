// Verify MSVC /W3 /WX parity for inline infinite recursion, MSVC declspecs,
// variadic __fastcall, C same-width constant conversions, SEH __except filter
// CFG modeling, SIMD self-merge initialization, and discarded variable
// expression statements: zero false positives AND zero false negatives.

// 1. MSVC-silent cases must compile cleanly under /W3 /WX.
// RUN: %clang_cl -m64 /TC /W3 /WX /Zs -- %s
// RUN: %clang_cl -m32 /TC /W3 /WX /Zs -- %s
// RUN: %clang_cl -m64 /TP /W3 /WX /Zs -- %s
// RUN: %clang_cl -m64 /TC /W3 /WX /wd4305 /DNEG_C_OVERFLOW /Zs -- %s

// 2. Genuine violations (zero false negatives) must still diagnose under /W3 /WX.
// RUN: not %clang_cl -m64 /TP /W3 /WX /DNEG_CALLED_INLINE_REC /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-REC %s
// RUN: not %clang_cl -m64 /TP /W3 /WX /DNEG_CALLED_USING_REC /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-REC %s
// RUN: not %clang_cl -m64 /TP /W3 /WX /DNEG_DLLEXPORT_INLINE_REC /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-REC %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_NONINLINE_REC /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-REC %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_SPECTRE_BAD /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-SPECTRE %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_GUARD_BAD /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-GUARD %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_C_OVERFLOW /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-CONV %s
// RUN: not %clang_cl -m64 /TP /W3 /WX /DNEG_CPP_CHAR255 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-CONV %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_SIMD_UNINIT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_MS_SIMD_UNINIT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_MS_SIMD_USERFN /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_MS_SIMD_ARG1 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_PLAIN_STRUCT_SELFINIT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_SCALAR_SELFINIT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_REAL_UNINIT_CAST /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_REAL_UNINIT_CALL /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_SEH_UNINIT_IN_EXCEPT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_SEH_UNINIT_AFTER /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /we4701 /DNEG_SEH_MAYBE_4701 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-MAYBE %s
// RUN: %clang_cl -m64 /TC /W3 /WX /DTEST_GNU_VEC_SIMD /Zs -- %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_MS_SIMD_ARG0_SUBSCRIPT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TP /W3 /WX /DNEG_MS_SIMD_NS_USER /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_DISCARDED_VOLATILE /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_SEH_NESTED_UNINIT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_SEH_EMPTY_TRY_UNINIT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-UNINIT %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_SEH_MISSING_RETURN /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-RETTYPE %s
// RUN: not %clang_cl -m64 /TC /W3 /WX /DNEG_EXPLICIT_LIB_CONFLICT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-CONFLICT %s

// ERR-REC: all paths through this function will call itself
// ERR-SPECTRE: 'spectre' attribute argument not supported: 'bogus'
// ERR-GUARD: 'guard' attribute argument not supported: 'bogus'
// ERR-CONV: implicit conversion from 'int' to
// ERR-UNINIT: is uninitialized when used
// ERR-MAYBE: may be uninitialized when used
// ERR-RETTYPE: non-void function does not return a value
// ERR-CONFLICT: conflicting types for 'acosh'

// Uncalled inline infinite recursion (e.g. header wrappers) must not warn.
static __inline int uncalled_inline_rec(int x) { return uncalled_inline_rec(x); }
#ifdef __cplusplus
inline int uncalled_cpp_inline_rec(int x) { return uncalled_cpp_inline_rec(x); }
// Redeclaration + UsingShadowDecl (stlport _cstdio.h pattern): must still be
// recognized as self-recursive and deferred when uncalled.
extern "C" int __cdecl stlport_vsnprintf(char *, unsigned int, const char *);
namespace std_repro {
using ::stlport_vsnprintf;
}
inline int stlport_vsnprintf(char *s1, unsigned int n, const char *s2) {
  return std_repro::stlport_vsnprintf(s1, n, s2);
}
#endif

// Supported MSVC declspecs and variadic __fastcall.
__declspec(spectre(nomitigation)) int test_spectre(int x) { return x + 1; }
__declspec(guard(suppress)) int test_guard_suppress(int x) { return x + 1; }
int __fastcall test_varargs_fastcall(const char *fmt, ...);

// In C mode, same-width positive literals assigned to signed char/short do not
// warn under MSVC /W3.
#ifndef __cplusplus
char c_128 = 128;
char c_255 = 255;
short s_32768 = 32768;
short s_65535 = 65535;
void test_c_same_width_const(void) {
  char lc = 200;
  short ls = 40000;
  (void)lc;
  (void)ls;
}
#endif

// SEH __except filter initializes variable used in handler block, and
// post-__try/__except use (seh0029 pattern) is only conditionally uninit
// (C4701, silent at /W3). Also verify __try-init used in __except and
// both-branches-return without false -Wreturn-type.
unsigned long _exception_code(void);
void seh_fault(volatile int *p) { *p = 1; }
unsigned long test_seh_filter_init(volatile int *p) {
  unsigned long code;
  __try {
    *p = 1;
    return 0;
  } __except (code = _exception_code(), 1) {
    return code;
  }
}

int test_seh0029_after_try(volatile int *p) {
  int counter = 0;
  unsigned long code;
  __try {
    counter += 1;
    seh_fault(p);
  } __except ((code = _exception_code()), 1) {
    counter += 1;
  }
  if (counter != 2)
    return -1;
  if (code != 0xC0000005UL)
    return -1;
  return 0;
}

int test_seh_init_in_try_use_in_except(volatile int *p) {
  int x;
  __try {
    x = 42;
    *p = 1;
    return 0;
  } __except (1) {
    return x;
  }
}

int test_seh_both_return(volatile int *p) {
  __try {
    *p = 1;
    return 1;
  } __except (1) {
    return 2;
  }
}

int test_seh_nested_try(volatile int *p) {
  int x;
  __try {
    __try {
      x = 1;
      *p = 1;
    } __except (1) {
      return x;
    }
    return x;
  } __except (1) {
    return x;
  }
}

int test_seh_empty_try_init(void) {
  int x = 1;
  __try {
  } __except (1) {
    return x;
  }
  return 0;
}

// SSE scalar lane-merge intrinsics (_mm_cvtss_sd, _mm_cvtsd_ss,
// _mm_cvtsi32_sd, _mm_cvtsi32_ss, _mm_move_ss) do not warn C4700 on arg 0
// for either GNU vector types or MSVC __declspec(intrin_type) structs/unions.
#ifdef TEST_GNU_VEC_SIMD
typedef float gnu_m128 __attribute__((__vector_size__(16)));
typedef double gnu_m128d __attribute__((__vector_size__(16)));
gnu_m128d _mm_cvtss_sd(gnu_m128d, gnu_m128);
gnu_m128 _mm_move_ss(gnu_m128, gnu_m128);
double test_gnu_simd_self_init(gnu_m128 x) {
  gnu_m128d d = _mm_cvtss_sd(d, x);
  gnu_m128 f = _mm_move_ss(f, x);
  return d[0] + f[0];
}
#else
typedef union __declspec(intrin_type) __declspec(align(16)) ms_m128 {
  float f[4];
} ms_m128;
typedef struct __declspec(intrin_type) __declspec(align(16)) ms_m128d {
  double d[2];
} ms_m128d;
#ifdef __cplusplus
extern "C" {
#endif
ms_m128d _mm_cvtss_sd(ms_m128d, ms_m128);
ms_m128d _mm_cvtsi32_sd(ms_m128d, int);
ms_m128 _mm_cvtsd_ss(ms_m128, ms_m128d);
ms_m128 _mm_cvtsi32_ss(ms_m128, int);
ms_m128 _mm_move_ss(ms_m128, ms_m128);
ms_m128d _mm_add_pd(ms_m128d, ms_m128d);
ms_m128d user_simd_fn(ms_m128d, ms_m128);
#ifdef __cplusplus
}
#endif

double test_ms_simd_self_init(ms_m128 x, int i) {
  ms_m128d d = _mm_cvtss_sd(d, x);
  ms_m128d d2 = _mm_cvtsi32_sd(d2, i);
  ms_m128 f = _mm_cvtsd_ss(f, d);
  ms_m128 f2 = _mm_cvtsi32_ss(f2, i);
  ms_m128 f3 = _mm_move_ss(f3, x);
  return d.d[0] + d2.d[0] + f.f[0] + f2.f[0] + f3.f[0];
}

double test_ms_simd_self_assign(ms_m128 x) {
  ms_m128d d;
  d = _mm_cvtss_sd(d, x);
  return d.d[0];
}
#endif

// Discarded variable expression statements (like UNREFERENCED_PARAMETER).
int test_discarded_expr_stmts(int cond) {
  int wow64;
  int second_page_offset;
  int branch_var;
  (int)wow64;
  second_page_offset;
  if (cond)
    (int)branch_var;
  return cond;
}

#ifndef __cplusplus
// Headerless redefinitions of C99/C11 math/CRT names must not warn against
// Clang's implicit library builtins under MSVC compatibility mode.
#ifndef NEG_EXPLICIT_LIB_CONFLICT
int acosh(double a0) { (void)a0; return 0; }
int cabs(double a0) { (void)a0; return 0; }
int carg(double a0) { (void)a0; return 0; }
#endif
#endif

// Negative (must-warn) test cases:
#ifdef NEG_CALLED_INLINE_REC
inline int called_inline_rec(int x) { return called_inline_rec(x); }
int call_it(int x) { return called_inline_rec(x); }
#endif

#ifdef NEG_CALLED_USING_REC
int call_stlport_vsnprintf(char *s, unsigned int n, const char *f) {
  return std_repro::stlport_vsnprintf(s, n, f);
}
#endif

#ifdef NEG_DLLEXPORT_INLINE_REC
__declspec(dllexport) inline int exported_inline_rec(int x) {
  return exported_inline_rec(x);
}
#endif

#ifdef NEG_NONINLINE_REC
int noninline_rec(int x) { return noninline_rec(x); }
#endif

#ifdef NEG_SPECTRE_BAD
__declspec(spectre(bogus)) int bad_spectre(int x) { return x; }
#endif

#ifdef NEG_GUARD_BAD
__declspec(guard(bogus)) int bad_guard(int x) { return x; }
#endif

#ifdef NEG_C_OVERFLOW
void neg_c_overflow(void) {
  char c = 256;
  unsigned short u = 0x10000;
  (void)c;
  (void)u;
}
#endif

#ifdef NEG_CPP_CHAR255
void neg_cpp_char255(void) {
  char c = 255;
  (void)c;
}
#endif

#ifdef NEG_SIMD_UNINIT
typedef double v2df __attribute__((__vector_size__(16)));
v2df neg_simd_uninit(void) {
  v2df d;
  return d;
}
#endif

#ifdef NEG_MS_SIMD_UNINIT
ms_m128d neg_ms_simd_uninit(void) {
  ms_m128d d;
  return d;
}
#endif

#ifdef NEG_MS_SIMD_USERFN
double neg_ms_simd_userfn(ms_m128 x) {
  ms_m128d d = user_simd_fn(d, x);
  return d.d[0];
}
#endif

#ifdef NEG_MS_SIMD_ARG1
double neg_ms_simd_arg1(void) {
  ms_m128 u;
  ms_m128d d = _mm_cvtss_sd(d, u);
  return d.d[0];
}
#endif

#ifdef NEG_PLAIN_STRUCT_SELFINIT
struct PlainStruct {
  double d[2];
};
struct PlainStruct merge_plain(struct PlainStruct a, double x);
struct PlainStruct neg_plain_struct_selfinit(double x) {
  struct PlainStruct p = merge_plain(p, x);
  return p;
}
#endif

#ifdef NEG_SCALAR_SELFINIT
int neg_scalar_selfinit(void) {
  int x = x + 1;
  return x;
}
#endif

#ifdef NEG_REAL_UNINIT_CAST
int neg_real_uninit_cast(void) {
  int a;
  return (int)a;
}
#endif

#ifdef NEG_REAL_UNINIT_CALL
void sink_int(int x);
void neg_real_uninit_call(void) {
  int a;
  sink_int(a);
}
#endif

// Anti-vacuous SEH negative tests: ExceptBlock must actually be analyzed!
#ifdef NEG_SEH_UNINIT_IN_EXCEPT
unsigned long neg_seh_uninit_in_except(volatile int *p) {
  unsigned long code;
  __try {
    *p = 1;
    return 0;
  } __except (1) {
    return code;
  }
}
#endif

#ifdef NEG_SEH_UNINIT_AFTER
unsigned long neg_seh_uninit_after(volatile int *p) {
  unsigned long code;
  __try {
    *p = 1;
  } __except (1) {
  }
  return code;
}
#endif

#ifdef NEG_SEH_MAYBE_4701
int neg_seh_maybe_4701(volatile int *p) {
  int counter = 0;
  unsigned long code;
  __try {
    counter += 1;
    seh_fault(p);
  } __except ((code = _exception_code()), 1) {
    counter += 1;
  }
  if (counter != 2)
    return -1;
  if (code != 0xC0000005UL)
    return -1;
  return 0;
}
#endif

#ifdef NEG_MS_SIMD_ARG0_SUBSCRIPT
double neg_ms_simd_arg0_subscript(ms_m128d arr[2], ms_m128 x) {
  int uninit_idx;
  ms_m128d d = _mm_cvtss_sd(arr[uninit_idx], x);
  return d.d[0];
}
#endif

#ifdef NEG_MS_SIMD_NS_USER
namespace user_ns {
ms_m128 _mm_move_ss(ms_m128, ms_m128);
}
float neg_ms_simd_ns_user(ms_m128 x) {
  ms_m128 f = user_ns::_mm_move_ss(f, x);
  return f.f[0];
}
#endif

#ifdef NEG_DISCARDED_VOLATILE
void neg_discarded_volatile(void) {
  volatile int v;
  v;
}
#endif

#ifdef NEG_SEH_NESTED_UNINIT
int neg_seh_nested_uninit(volatile int *p) {
  int x;
  __try {
    __try {
      *p = 1;
    } __except (1) {
      return x;
    }
    return 0;
  } __except (1) {
    return 1;
  }
}
#endif

#ifdef NEG_SEH_EMPTY_TRY_UNINIT
int neg_seh_empty_try_uninit(void) {
  int x;
  __try {
  } __except (1) {
    return x;
  }
  return 0;
}
#endif

#ifdef NEG_SEH_MISSING_RETURN
int neg_seh_missing_return(volatile int *p) {
  __try {
    *p = 1;
  } __except (1) {
    return 2;
  }
}
#endif

#ifdef NEG_EXPLICIT_LIB_CONFLICT
double acosh(double);
int acosh(double a0) { (void)a0; return 0; }
#endif
