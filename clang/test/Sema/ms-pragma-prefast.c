// RUN: %clang_cc1 -fsyntax-only -fms-extensions -Wunknown-pragmas -Werror -verify %s
// expected-no-diagnostics

#pragma prefast(push)
#pragma prefast(suppress: 28182, "WDK CRT header prefast suppression")
int prefast_test(int x) {
  return x + 1;
}
#pragma prefast(pop)
