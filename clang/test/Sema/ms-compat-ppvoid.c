// RUN: %clang_cc1 -fsyntax-only -triple x86_64-pc-windows-msvc -fms-compatibility -Wall -Wextra -verify=ms %s
// RUN: %clang_cc1 -fsyntax-only -triple x86_64-pc-windows-msvc -fms-compatibility -Wno-microsoft-cast -verify=ms-nowarn %s
// RUN: %clang_cc1 -fsyntax-only -triple x86_64-unknown-linux-gnu -verify=std %s

struct Opaque;
struct Foo { int x; };

void take_ppvoid(void **out); // ms-note 4 {{passing argument to parameter 'out' here}} ms-nowarn-note 2 {{passing argument to parameter 'out' here}} std-note 4 {{passing argument to parameter 'out' here}}
void take_const_ppvoid(const void **out); // ms-note {{passing argument to parameter 'out' here}} std-note {{passing argument to parameter 'out' here}}

void test_valid(void) {
  struct Foo *p = 0;
  struct Opaque *op = 0;
  take_ppvoid(&p); // ms-warning {{implicit conversion passing 'struct Foo **' to parameter of type 'void **' is a Microsoft extension}} std-error {{incompatible pointer types passing 'struct Foo **' to parameter of type 'void **'}}
  take_ppvoid(&op); // ms-warning {{implicit conversion passing 'struct Opaque **' to parameter of type 'void **' is a Microsoft extension}} std-error {{incompatible pointer types passing 'struct Opaque **' to parameter of type 'void **'}}
  take_const_ppvoid(&p); // ms-warning {{implicit conversion passing 'struct Foo **' to parameter of type 'const void **' is a Microsoft extension}} std-error {{incompatible pointer types passing 'struct Foo **' to parameter of type 'const void **'}}
}

void test_invalid(void) {
  const struct Foo *cp = 0;
  void (*fp)(void) = 0;
  take_ppvoid(&cp); // ms-error {{incompatible pointer types passing 'const struct Foo **' to parameter of type 'void **'}} ms-nowarn-error {{incompatible pointer types passing 'const struct Foo **' to parameter of type 'void **'}} std-error {{incompatible pointer types passing 'const struct Foo **' to parameter of type 'void **'}}
  take_ppvoid(&fp); // ms-error {{incompatible pointer types passing 'void (**)(void)' to parameter of type 'void **'}} ms-nowarn-error {{incompatible pointer types passing 'void (**)(void)' to parameter of type 'void **'}} std-error {{incompatible pointer types passing 'void (**)(void)' to parameter of type 'void **'}}
}
