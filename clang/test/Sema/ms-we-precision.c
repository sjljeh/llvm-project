// Verify exact MSVC semantics for /we4101, /we4189, /we4311, /we4305, /we4477,
// /we4313, and /we4090 across MSVC compatibility versions (19.29 vs 19.33+):
// zero false positives AND zero false negatives.

// 1. All MSVC-silent cases must compile cleanly under /W3 /WX + ReactOS /we flags.
// RUN: %clang_cl -m64 /TC /W3 /WX /we4090 /we4101 /we4189 /we4311 /we4477 /we4313 /Zs -- %s
// RUN: %clang_cl -m32 /TC /W3 /WX /we4090 /we4101 /we4189 /we4311 /we4477 /we4313 /Zs -- %s
// RUN: %clang_cl -m64 /TP /W3 /WX /we4090 /we4101 /we4189 /we4311 /we4477 /we4313 /Zs -- %s
// RUN: %clang_cl -m64 /TP /W3 /WX /we4101 /we4189 -fms-compatibility-version=19.29 /DCHECK_CONSTEXPR_VS2019 /Zs -- %s

// 2. Genuine violations (zero false negatives) must still trigger errors.
// RUN: not %clang_cl -m64 /TC /W3 /we4101 /DNEG_4101 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4101 %s
// RUN: not %clang_cl -m64 /TC /W3 /we4189 /DNEG_4189 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4189 %s
// RUN: not %clang_cl -m64 /TP /W3 /we4189 -fms-compatibility-version=19.33 /DCHECK_CONSTEXPR_VS2019 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4189 %s
// RUN: not %clang_cl -m64 /TC /W3 /we4311 /DNEG_4311 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4311 %s
// RUN: not %clang_cl -m64 /TC /W3 /we4305 /DNEG_4305 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4305 %s
// RUN: not %clang_cl -m64 /TC /W3 /we4305 /DNEG_4305_ENUM /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4305-ENUM %s
// RUN: %clang_cl -m64 /TC /W3 /we4305 /DNEG_4305_SUPPRESS /Zs -- %s
// RUN: not %clang_cl -m64 /TC /W3 /we4477 /DNEG_4477 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4477 %s
// RUN: not %clang_cl -m64 /TC /W3 /we4313 /DNEG_4313 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4313 %s
// RUN: not %clang_cl -m64 /TC /W3 /we4090 /DNEG_4090_DIRECT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4090 %s
// RUN: not %clang_cl -m64 /TC /W3 /we4090 /DNEG_4090_OUTER_PP /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4090 %s
// RUN: not %clang_cl -m64 /TC /W3 /we4090 -fms-compatibility-version=19.29 /DNEG_4090_NESTED_VS2019 /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4090 %s
// RUN: %clang_cl -m64 /TC /W3 /we4090 -fms-compatibility-version=19.33 /DNEG_4090_NESTED_VS2019 /Zs -- %s
// RUN: not %clang_cl -m64 /TC /W3 /we4090 -fms-compatibility-version=19.29 /DNEG_4090_NESTED_VOLATILE /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4090 %s
// RUN: %clang_cl -m64 /TC /W3 /we4090 -fms-compatibility-version=19.33 /DNEG_4090_NESTED_VOLATILE /Zs -- %s
// RUN: not %clang_cl -m64 /TC /W3 /we4090 /DNEG_4090_PRETTY_FUNC /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4090 %s
// RUN: not %clang_cl -m64 /TP /W3 /we4101 -fms-compatibility-version=19.33 /DNEG_4101_DEF_CTOR /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-4101-DEF %s
// RUN: %clang_cl -m64 /TP /W3 /we4189 /wd4101 -fms-compatibility-version=19.33 /DNEG_4101_DEF_CTOR /Zs -- %s

// ERR-4101: unused variable 'uninit_local'
// ERR-4101-DEF: unused variable 'def_ctor_local'
// ERR-4189: unused variable
// ERR-4311: cast to smaller integer type 'unsigned long' from 'void *'
// ERR-4305: cast to smaller integer type 'unsigned char' from 'void *'
// ERR-4305-ENUM: cast to smaller integer type 'enum InterfaceType' from 'void *'
// ERR-4477: format specifies type 'int' but the argument has type 'long long'
// ERR-4313: more '%' conversions than data arguments
// ERR-4090: discards qualifiers

#ifdef __cplusplus
extern "C" {
#else
typedef unsigned short wchar_t;
#endif
int printf(const char *, ...);
int wprintf(const wchar_t *, ...);
#ifdef __cplusplus
}
#endif

// File-scope static and static const are never C4101 / C4189.
static const int unused_file_const = 42;
static int unused_file_var = 7;

void test_unused_locals_ok(void) {
  static int unused_static_local = 1;
  static int unused_static_local_uninit;
  int assigned_after_init;
  assigned_after_init = 1;
}

#ifdef CHECK_CONSTEXPR_VS2019
void test_constexpr_local(void) {
  constexpr int unused_cx = 5;
}
#endif

enum InterfaceType { IF_Internal = 0, IF_Isa = 1 };

#if !defined(NEG_4305) && !defined(NEG_4305_ENUM) && !defined(NEG_4305_SUPPRESS)
// (unsigned char)PVOID, (unsigned short)PVOID, and (enum E)PVOID/PINT are
// C4305 (not C4311) and silent under /W3 /we4311.
unsigned char test_pvoid_to_uchar(void *p) { return (unsigned char)p; }
unsigned short test_pvoid_to_ushort(void *p) { return (unsigned short)p; }
#ifndef __cplusplus
enum InterfaceType test_pvoid_to_enum(void *p) { return (enum InterfaceType)p; }
enum InterfaceType test_pint_to_enum(int *p) { return (enum InterfaceType)p; }
#endif
#endif

// Non-literal format string (format-security) is not C4477, and %.*S is valid
// on Windows MSVCRT.
void test_format_ok(const char *s, int n, const wchar_t *ws) {
  printf(s);
  printf("%.*S", n, ws);
  printf("%S", ws);
  wprintf(L"%.*S", n, s);
}

#ifndef __cplusplus
void take_const_pp(const char **p);
void take_pchar(char *p);
void test_c_qual_ok(char **pp) {
  take_const_pp(pp);
  take_pchar(__FUNCTION__);
}
#else
void take_pchar(char *p);
void test_cpp_func_ok(void) {
  take_pchar(__FUNCTION__);
}
#endif

#ifdef NEG_4101
void neg_4101(void) { int uninit_local; }
#endif

#ifdef NEG_4189
void neg_4189(void) { int init_local = 1; }
#endif

#ifdef NEG_4311
unsigned long neg_4311(void *p) { return (unsigned long)p; }
#endif

#ifdef NEG_4305
unsigned char neg_4305(void *p) { return (unsigned char)p; }
#endif

#ifdef NEG_4305_ENUM
enum InterfaceType neg_4305_enum(void *p) { return (enum InterfaceType)p; }
#endif

#ifdef NEG_4305_SUPPRESS
unsigned char neg_4305_suppressed(void *p) {
#pragma warning(suppress: 4305)
  return (unsigned char)p;
}
enum InterfaceType neg_4305_enum_suppressed(void *p) {
#pragma warning(suppress: 4305)
  return (enum InterfaceType)p;
}
#endif

#ifdef NEG_4477
void neg_4477(long long ll) { printf("%d", ll); }
#endif

#ifdef NEG_4313
void neg_4313(void) { printf("%d %d", 1); }
#endif

#ifdef NEG_4090_DIRECT
void neg_4090_direct(const char *cp) {
  char *p = cp;
  (void)p;
}
#endif

#ifdef NEG_4090_OUTER_PP
void take_pp(char **p);
void neg_4090_outer(char *const *p) { take_pp(p); }
#endif

#ifdef NEG_4090_NESTED_VS2019
void take_pp2(char **p);
void neg_4090_nested(const char **p) { take_pp2(p); }
#endif

#ifdef NEG_4090_NESTED_VOLATILE
void take_pp_vol(char **p);
void neg_4090_nested_vol(volatile char **p) { take_pp_vol(p); }
#endif

#ifdef NEG_4090_PRETTY_FUNC
void neg_4090_pretty_func(void) { take_pchar(__PRETTY_FUNCTION__); }
#endif

#ifdef NEG_4101_DEF_CTOR
struct HasDefArgCtor {
  int v;
  constexpr HasDefArgCtor(int x = 0) : v(x) {}
};
void neg_4101_def_ctor(void) { HasDefArgCtor def_ctor_local; }
#endif
