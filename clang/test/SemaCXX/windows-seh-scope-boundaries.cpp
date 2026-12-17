// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -std=c++17 -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -std=c++17 -fsyntax-only -verify %s

extern "C" {
unsigned long __cdecl _exception_code(void);
void *__cdecl _exception_info(void);
int __cdecl _abnormal_termination(void);
}

// SEH scope checks must stop at lambda and local-class function boundaries,
// and _abnormal_termination must be rejected outside __finally blocks.

void lambda_in_filter_exception_code() {
  __try {
  } __except (([&]() { return _exception_code() == 1; })()) { // expected-error {{'_exception_code' only allowed in __except block or filter expression}}
  }
}

void lambda_in_except_exception_code() {
  __try {
  } __except (1) {
    auto f = [&]() { return _exception_code(); }; // expected-error {{'_exception_code' only allowed in __except block or filter expression}}
    (void)f();
  }
}

void lambda_in_filter_exception_info() {
  __try {
  } __except (([&]() { return _exception_info() != nullptr; })()) { // expected-error {{'_exception_info' only allowed in __except filter expression}}
  }
}

void lambda_in_finally_abnormal_termination() {
  __try {
  } __finally {
    auto f = [&]() { return _abnormal_termination(); }; // expected-error {{'_abnormal_termination' only allowed in __finally block}}
    (void)f();
  }
}

void lambda_in_try_leave() {
  __try {
    auto f = [&]() { __leave; }; // expected-error {{'__leave' statement not in __try block}}
    f();
  } __except (1) {
  }
}

void local_class_in_except() {
  __try {
  } __except (1) {
    struct S {
      static unsigned long g() { return _exception_code(); } // expected-error {{'_exception_code' only allowed in __except block or filter expression}}
      unsigned long c = _exception_code(); // expected-error {{'_exception_code' only allowed in __except block or filter expression}}
    };
    (void)S::g();
  }
}

void local_class_in_finally() {
  __try {
  } __finally {
    struct S {
      static int g() { return _abnormal_termination(); } // expected-error {{'_abnormal_termination' only allowed in __finally block}}
    };
    (void)S::g();
  }
}

int toplevel_abnormal_termination() {
  return _abnormal_termination(); // expected-error {{'_abnormal_termination' only allowed in __finally block}}
}

int toplevel_dunder_abnormal_termination() {
  return __abnormal_termination(); // expected-error {{'__abnormal_termination' only allowed in __finally block}}
}

// Valid: lambda init-captures are evaluated in the enclosing SEH scope.
int valid_init_captures() {
  int r = 0;
  __try {
  } __except (([c = _exception_code(), p = _exception_info()]() { return c == 1 && p != nullptr; })()) {
    auto f = [c = _exception_code()]() { return static_cast<int>(c); };
    r = f();
  }
  __try {
  } __finally {
    auto g = [a = _abnormal_termination()]() { return a; };
    r += g();
  }
  return r;
}
