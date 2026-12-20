// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fdelayed-template-parsing -std=c++17 -DMS_DELAYED -Wno-microsoft-template -Wno-c++20-extensions -fsyntax-only -verify=ms %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -std=c++17 -Wno-microsoft-template -Wno-c++20-extensions -fsyntax-only -verify=strict %s

// 1. UCRT corecrt_internal_traits.h pattern: trailing decltype calling a
// function declared later in the translation unit.
template <typename Character>
struct __crt_char_traits;

template <>
struct __crt_char_traits<char> {
  template <typename... Params>
  static auto __cdecl taccess_s(Params&&... args) throw() // strict-note {{candidate template ignored: substitution failure}}
      -> decltype(_access_s(args...)) {
    return _access_s(args...);
  }
};

extern "C" int __cdecl _access_s(const char *path, int mode);

int test_ucrt_traits(const char *p) {
  return __crt_char_traits<char>::taccess_s(p, 0); // strict-error {{no matching function for call to 'taccess_s'}}
}

// SFINAE still eliminates candidates whose target is truly undeclared.
struct SfinaeMissing {
  template <typename... Params>
  static auto call(Params&&... args) -> decltype(never_declared(args...));
  static int call(...) { return 42; }
};
int test_sfinae_missing() { return SfinaeMissing::call(1, 2); }

// SFINAE finds late-declared functions under MSVC delayed template parsing.
struct SfinaeLate {
  template <typename... Params>
  static auto call(Params&&... args) -> decltype(late_fn(args...)) {
    return late_fn(args...);
  }
  static char call(...) { return 0; }
};
int late_fn(int, int);
#ifdef MS_DELAYED
static_assert(sizeof(SfinaeLate::call(1, 2)) == sizeof(int), "");
#else
static_assert(sizeof(SfinaeLate::call(1, 2)) == sizeof(char), "");
#endif

// 2. UCRT corecrt_internal_stdio_output.h pattern: unqualified lookup into
// multi-level dependent base class followed by '<' ... '>'.
template <typename Character>
class common_data {
protected:
  Character const *_format_it;
  template <typename U> int fn_tmpl(U u) { return (int)u; }
};

template <typename Character>
class output_adapter_data : public common_data<Character> {};

template <typename Character>
class standard_base : public output_adapter_data<Character> {};

template <typename Character>
class format_validation_base : public standard_base<Character> {};

template <typename Character>
class positional_parameter_base : public format_validation_base<Character> {
public:
  int check() {
    int r = 0;
    if (*_format_it < '0' || *_format_it > '9') // strict-error {{expected ')'}} strict-note {{to match this '('}} strict-error {{no member named '_format_it'}}
      r += 1;
    r += fn_tmpl<int>(42);
    return r;
  }
};

int run_stdio(positional_parameter_base<char> &p) {
  return p.check(); // strict-note {{in instantiation of member function}}
}

// ms-no-diagnostics
