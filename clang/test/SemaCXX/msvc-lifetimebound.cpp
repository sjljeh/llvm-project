// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -std=c++20 -Wdangling -verify %s

const int &identity(const int &x [[msvc::lifetimebound]]) {
  return x;
}

struct Holder {
  int value;
  const int &get() const [[msvc::lifetimebound]] { return value; }
};

void test_dangling() {
  const int &r1 = identity(42); // expected-warning {{temporary bound to local reference 'r1' will be destroyed at the end of the full-expression}}
  (void)r1;

  const int &r2 = Holder{1}.get(); // expected-warning {{temporary bound to local reference 'r2' will be destroyed at the end of the full-expression}}
  (void)r2;

  int local = 7;
  const int &ok = identity(local);
  (void)ok;
}
