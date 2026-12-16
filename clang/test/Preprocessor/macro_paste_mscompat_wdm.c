// RUN: %clang_cc1 -E -P -fms-compatibility -Werror %s | FileCheck %s
// RUN: %clang_cc1 -fsyntax-only -fms-compatibility -DCHECK_WARN -verify %s
// RUN: %clang_cc1 -fsyntax-only -fms-compatibility -fms-conforming-preprocessor -DCHECK_CONFORMING -verify=conforming %s

// Pattern from ARM64 WDK km\wdm.h: &##_variable must not fail under
// -fms-compatibility even with -Werror.
#define PREVENT_WRITEBACK(_var) ((void *)&##_var)
void *test_amp_paste(void) {
  static int reg = 0;
  // CHECK: return ((void *)&reg);
  return PREVENT_WRITEBACK(reg);
#ifdef CHECK_CONFORMING
  // conforming-warning@-2 {{pasting formed '&reg', an invalid preprocessing token}}
#endif
}

#ifdef CHECK_WARN
// Other invalid token pastes under -fms-compatibility are warnings, not hard
// errors.
#define BAD_PASTE(x) x ## +
int test_other_paste(int a) {
  return BAD_PASTE(a) 1; // expected-warning {{pasting formed 'a+', an invalid preprocessing token}}
}
#endif

#ifdef CHECK_CONFORMING
// Under -fms-compatibility with -fms-conforming-preprocessor (/Zc:preprocessor
// or /std:c11+), invalid token pastes diagnose as warnings (matching MSVC
// warning C5103) rather than hard errors, and &##ident is no longer silently
// ignored.
#define BAD_PASTE(x) x ## +
int test_other_paste_conforming(int a) {
  return BAD_PASTE(a) 1; // conforming-warning {{pasting formed 'a+', an invalid preprocessing token}}
}
#endif
