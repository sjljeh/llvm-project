// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -Wunknown-pragmas -fsyntax-only -verify %s

void test_loop_diagnostics(float *a, int n) {
#pragma loop // expected-warning {{missing '(' after '#pragma loop' - ignoring}}
  for (int i = 0; i < n; ++i)
    a[i] = 0.0f;

#pragma loop(123) // expected-warning {{expected identifier in '#pragma loop' - ignored}}
  for (int i = 0; i < n; ++i)
    a[i] = 0.0f;

#pragma loop(bogus) // expected-warning {{unexpected argument 'bogus' to '#pragma loop'; expected 'no_vector', 'ivdep', or 'hint_parallel'}}
  for (int i = 0; i < n; ++i)
    a[i] = 0.0f;

#pragma loop(no_vector // expected-warning {{missing ')' after '#pragma loop' - ignoring}}
  for (int i = 0; i < n; ++i)
    a[i] = 0.0f;

#pragma loop(ivdep) extra // expected-warning {{extra tokens at end of '#pragma loop' - ignored}}
  for (int i = 0; i < n; ++i)
    a[i] = 0.0f;

#pragma loop(hint_parallel) // expected-warning {{missing '(' after '#pragma hint_parallel' - ignoring}}
  for (int i = 0; i < n; ++i)
    a[i] = 0.0f;

#pragma loop(hint_parallel(4) // expected-warning {{missing ')' after '#pragma loop' - ignoring}}
  for (int i = 0; i < n; ++i)
    a[i] = 0.0f;

#pragma loop(hint_parallel(4 // expected-warning {{missing ')' after '#pragma hint_parallel' - ignoring}}
  for (int i = 0; i < n; ++i)
    a[i] = 0.0f;

#pragma loop(hint_parallel(0))
  for (int i = 0; i < n; ++i)
    a[i] = 0.0f;
}
