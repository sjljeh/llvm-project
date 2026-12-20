// End-to-end test that clang-cl numeric /wd, /we, and #pragma warning control
// diagnostics matching MSVC (libtirpc, msi, shlwapi, user32, uniata patterns).

// RUN: %clang_cl /TC /W3 /we4047 /we4113 /we4133 /wd4047 /wd4113 /wd4133 /Zs -- %s
// RUN: %clang_cl /TP /W3 /WX /wd4838 /Zs -- %s
// RUN: not %clang_cl /TC /W3 /we4090 /Zs -DTEST_QUAL -- %s 2>&1 | FileCheck -check-prefix=ERR-QUAL %s
// RUN: %clang_cl /TC /W3 /we4090 /wd4090 /Zs -DTEST_QUAL -- %s
// RUN: %clang_cl /TC /W3 /we4090 /Zs -DTEST_SUPPRESS_OK -- %s
// RUN: not %clang_cl /TC /W3 /we4090 /Zs -DTEST_SUPPRESS_NEXT -- %s 2>&1 | FileCheck -check-prefix=ERR-QUAL %s
// ERR-QUAL: discards qualifiers

#ifdef __cplusplus
void test_narrow(void) {
  unsigned long arr[] = { -1 };
  (void)arr;
}
#else
#if !defined(TEST_QUAL) && !defined(TEST_SUPPRESS_OK) && !defined(TEST_SUPPRESS_NEXT)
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
