// RUN: %clang_cc1 -triple aarch64-windows-msvc -fms-extensions -fcxx-exceptions -fexceptions -fsyntax-only -verify=msvc %s
// RUN: %clang_cc1 -triple x86_64-windows-msvc -fms-extensions -fcxx-exceptions -fexceptions -fsyntax-only -verify=msvc %s
// RUN: %clang_cc1 -triple x86_64-linux-gnu -fcxx-exceptions -fexceptions -fsyntax-only -verify=itanium %s

// itanium-no-diagnostics

extern "C" void *_alloca(decltype(sizeof(0)));
extern "C" void *alloca(decltype(sizeof(0)));

void may_throw();
void use(void *);

void test_outside_catch() {
  use(_alloca(16));
  use(alloca(16));
  use(__builtin_alloca(16));
  try {
    use(_alloca(16));
    use(__builtin_alloca(16));
    may_throw();
  } catch (...) {
  }
}

void test_inside_catch() {
  try {
    may_throw();
  } catch (...) {
    use(_alloca(16)); // msvc-error {{'_alloca' cannot be called from within a catch block}}
    use(alloca(16)); // msvc-error {{'alloca' cannot be called from within a catch block}}
    use(__builtin_alloca(16)); // msvc-error {{'__builtin_alloca' cannot be called from within a catch block}}
    use(__builtin_alloca_uninitialized(16)); // msvc-error {{'__builtin_alloca_uninitialized' cannot be called from within a catch block}}
    use(__builtin_alloca_with_align(16, 64)); // msvc-error {{'__builtin_alloca_with_align' cannot be called from within a catch block}}
    {
      use(_alloca(32)); // msvc-error {{'_alloca' cannot be called from within a catch block}}
    }
    // A nested lambda has its own function scope and stack frame, so alloca is allowed.
    auto fn = []() {
      use(_alloca(16));
      use(__builtin_alloca(16));
    };
    fn();
  }
}

template <class T>
void test_template_catch(T n) {
  try {
    may_throw();
  } catch (...) {
    // Non-dependent argument type (size_t): diagnosed at template parse time.
    use(_alloca(sizeof(T))); // msvc-error {{'_alloca' cannot be called from within a catch block}}
    // Value- and type-dependent argument: diagnosed during template instantiation.
    use(_alloca(n)); // msvc-error {{'_alloca' cannot be called from within a catch block}}
    use(__builtin_alloca(n)); // msvc-error {{'__builtin_alloca' cannot be called from within a catch block}}
    try {
      may_throw();
    } catch (...) {
      use(_alloca(n)); // msvc-error {{'_alloca' cannot be called from within a catch block}}
    }
    // Still inside the outer catch handler after exiting the nested catch.
    use(_alloca(n)); // msvc-error {{'_alloca' cannot be called from within a catch block}}
    // Nested lambda inside a template catch handler remains allowed.
    auto fn = [n]() {
      use(_alloca(n));
      use(__builtin_alloca(n));
    };
    fn();
  }
}

void instantiate_template_catch() {
  test_template_catch<decltype(sizeof(0))>(16); // msvc-note {{in instantiation of function template specialization 'test_template_catch<unsigned long long>' requested here}}
}
