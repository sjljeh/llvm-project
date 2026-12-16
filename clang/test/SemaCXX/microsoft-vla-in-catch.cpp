// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fcxx-exceptions -fexceptions -verify %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fcxx-exceptions -fexceptions -verify %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fcxx-exceptions -fexceptions -verify %s
// RUN: %clang_cc1 -triple thumbv7-pc-windows-msvc -fcxx-exceptions -fexceptions -verify %s

void may_throw();

int vla_in_catch(int n) {
  int outer[n]; // OK outside catch
  try {
    may_throw();
  } catch (int) {
    int inner[n]; // expected-error {{variable length array cannot be declared inside a catch block}}
    return inner[0] + outer[0];
  }
  return outer[0];
}

int static_array_in_catch() {
  try {
    may_throw();
  } catch (...) {
    int fixed[8] = {};
    return fixed[0];
  }
  return 0;
}
