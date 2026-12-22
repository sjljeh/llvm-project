// End-to-end test that clang-cl numeric /wd, /we, and #pragma warning control
// diagnostics matching MSVC (libtirpc, msi, shlwapi, user32, uniata patterns).

// RUN: %clang_cl /TC /W3 /we4047 /we4113 /we4133 /wd4047 /wd4113 /wd4133 /Zs -- %s
// RUN: %clang_cl /TP /W3 /WX /wd4838 /Zs -- %s
// RUN: not %clang_cl /TC /W3 /we4090 /Zs -DTEST_QUAL -- %s 2>&1 | FileCheck -check-prefix=ERR-QUAL %s
// RUN: %clang_cl /TC /W3 /we4090 /wd4090 /Zs -DTEST_QUAL -- %s
// RUN: %clang_cl /TC /W3 /we4090 /Zs -DTEST_SUPPRESS_OK -- %s
// RUN: %clang_cl /TC /W3 /we4133 /we4090 /Zs -DTEST_SUPPRESS_ADVANCED -- %s
// RUN: not %clang_cl /TC /W3 /we4090 /Zs -DTEST_SUPPRESS_NEXT -- %s 2>&1 | FileCheck -check-prefix=ERR-QUAL %s
// RUN: not %clang_cl /TC /W3 /Zs -DTEST_PRAGMA_ERROR -- %s 2>&1 | FileCheck -check-prefix=ERR-QUAL %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.33 -Wunused-variable -Werror=unused-variable -x c++ -emit-pch -DTEST_SUPPRESS_PCH_HDR -o %t.pch %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.33 -Wunused-variable -Werror=unused-variable -x c++ -include-pch %t.pch -DTEST_SUPPRESS_PCH_USE -fsyntax-only %s
// RUN: not %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.33 -Wunused-variable -Werror=unused-variable -x c++ -include-pch %t.pch -DTEST_SUPPRESS_PCH_NEG -fsyntax-only %s 2>&1 | FileCheck -check-prefix=ERR-PCH-UNUSED %s
// ERR-QUAL: discards qualifiers
// ERR-PCH-UNUSED: unused variable 'still_unused'

#ifdef __cplusplus
#if defined(TEST_SUPPRESS_PCH_USE)
void use_pch_suppressed() { pch_suppressed<int>(); }
#elif defined(TEST_SUPPRESS_PCH_NEG)
void use_pch_neg() { pch_suppressed_next<int>(); }
#elif defined(TEST_SUPPRESS_PCH_HDR)
template <typename T> void pch_suppressed() {
#pragma warning(suppress: 4101)
  T suppressed_unused;
}
template <typename T> void pch_suppressed_next() {
#pragma warning(suppress: 4101)
  T suppressed_unused;
  T still_unused;
}
#else
void test_narrow(void) {
  unsigned long arr[] = { -1 };
  (void)arr;
}
#endif
#else
#if !defined(TEST_QUAL) && !defined(TEST_SUPPRESS_OK) && !defined(TEST_SUPPRESS_NEXT) && !defined(TEST_SUPPRESS_ADVANCED) && !defined(TEST_PRAGMA_ERROR)
struct A { int a; };
struct B { int b; };
void take_a(struct A *p);
void take_int(int x);
void take_fn(void (*f)(struct A *));
void other_fn(struct B *p);

void test_c(struct B *bp, void *vp) {
  take_a(bp);
  take_int(vp);
  take_fn(other_fn);
}
#elif defined(TEST_SUPPRESS_OK)
void test_suppress_ok(const int *cp) {
#pragma warning(suppress: 4090)
  // Comment between pragma and statement must still be suppressed.
  int *p = cp;
  (void)p;
}
#elif defined(TEST_SUPPRESS_ADVANCED)
struct S1 { int a; };
struct S2 { int b; };
#define SUP4090 __pragma(warning(suppress: 4090))
void test_suppress_advanced(const int *cp, struct S1 *s1) {
  // DefaultError warning C4133 must be suppressible via #pragma warning(suppress:).
#pragma warning(suppress: 4133)
  struct S2 *s2 = s1;
  (void)s2;

  // __pragma inside object-like macro must suppress the following line only.
  SUP4090
  int *p1 = cp;
  (void)p1;

  // _Pragma on the same line must suppress the following statement on that line.
  _Pragma("warning(suppress: 4090)") int *p2 = cp;
  (void)p2;

  // #ifdef between #pragma warning(suppress:) and statement must still suppress.
#pragma warning(suppress: 4090)
#ifdef TEST_SUPPRESS_ADVANCED
  int *p3 = cp;
  (void)p3;
#endif

  // Stacked __pragma(warning(suppress:)) must suppress both IDs.
  __pragma(warning(suppress: 4090)) __pragma(warning(suppress: 4133))
  int *p4 = cp;
  (void)p4;
}
#elif defined(TEST_PRAGMA_ERROR)
#pragma warning(error: 4090)
void test_pragma_error(const int *cp) {
  int *p = cp;
  (void)p;
}
#elif defined(TEST_SUPPRESS_NEXT)
void test_suppress_next(const int *cp) {
#pragma warning(suppress: 4090)
  int *p1 = cp;
  int *p2 = cp; // Must still diagnose on the line after!
  (void)p1; (void)p2;
}
#else
void test_qual(const int *cp) {
  int *p = cp;
  (void)p;
}
#endif
#endif
