// RUN: %clang_cc1 -triple arm64ec-pc-windows-msvc -fms-extensions -verify %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -verify=nonec %s

// nonec-no-diagnostics

void _Arm64XGenerateThunk(unsigned int);

void ok_exit(void) {
  _Arm64XGenerateThunk(1);
}

void ok_entry(void) {
  _Arm64XGenerateThunk(2);
}

void bad_zero(void) {
  _Arm64XGenerateThunk(0); // expected-error {{argument value 0 is outside the valid range [1, 2]}}
}

void bad_three(void) {
  _Arm64XGenerateThunk(3); // expected-error {{argument value 3 is outside the valid range [1, 2]}}
}

void bad_nonconst(unsigned int k) {
  _Arm64XGenerateThunk(k); // expected-error {{argument to '_Arm64XGenerateThunk' must be a constant integer}}
}
