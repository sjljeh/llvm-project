// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fdelayed-template-parsing -std=c++17 -DMS_DELAYED -Wno-microsoft-template -Wno-c++20-extensions -fsyntax-only -verify=ms %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fdelayed-template-parsing -std=c++17 -DMS_DELAYED -Wmicrosoft-template -Wno-c++20-extensions -fsyntax-only -verify=mswarn %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fdelayed-template-parsing -std=c++20 -DMS_DELAYED -DMS_CXX20 -Wno-microsoft-template -fsyntax-only -verify=ms %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -std=c++17 -Wno-microsoft-template -Wno-c++20-extensions -fsyntax-only -verify=strict %s

// 1. UCRT corecrt_internal_traits.h pattern: trailing decltype calling a
// function declared later in the translation unit.
template <typename Character>
struct __crt_char_traits;

template <>
struct __crt_char_traits<char> {
  template <typename... Params>
  static auto __cdecl taccess_s(Params&&... args) throw() // strict-note {{candidate template ignored: substitution failure}}
      -> decltype(_access_s(args...)) { // mswarn-warning {{call to function '_access_s' that is neither visible in the template definition nor found by argument-dependent lookup is a Microsoft extension}}
    return _access_s(args...);
  }
};

extern "C" int __cdecl _access_s(const char *path, int mode); // mswarn-note {{'_access_s' should be declared prior to the call site}}

int test_ucrt_traits(const char *p) {
  return __crt_char_traits<char>::taccess_s(p, 0); // strict-error {{no matching function for call to 'taccess_s'}} \
                                                   // mswarn-note {{while substituting deduced template arguments into function template 'taccess_s'}}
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
  static auto call(Params&&... args) -> decltype(late_fn(args...)) { // mswarn-warning {{call to function 'late_fn' that is neither visible in the template definition nor found by argument-dependent lookup is a Microsoft extension}}
    return late_fn(args...);
  }
  static char call(...) { return 0; }
};
int late_fn(int, int); // mswarn-note {{'late_fn' should be declared prior to the call site}}
#ifdef MS_DELAYED
static_assert(sizeof(SfinaeLate::call(1, 2)) == sizeof(int), ""); // mswarn-note {{while substituting deduced template arguments into function template 'call'}}
#else
static_assert(sizeof(SfinaeLate::call(1, 2)) == sizeof(char), "");
#endif

// 2. UCRT corecrt_internal_stdio_output.h pattern: unqualified lookup into
// multi-level dependent base class followed by '<' ... '>'.
template <typename Character>
class common_data {
protected:
  Character const *_format_it; // strict-note {{declared as a non-template here}}
  template <typename U> int fn_tmpl(U u) { return (int)u; } // mswarn-note {{must qualify identifier to find this declaration in dependent base class}}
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
    if (*_format_it < '0' || *_format_it > '9') // strict-error {{expected ')'}} strict-note {{to match this '('}} strict-error {{no member named '_format_it'}} mswarn-warning 2{{use of undeclared identifier '_format_it'; unqualified lookup into dependent bases of class template 'positional_parameter_base' is a Microsoft extension}}
      r += 1;
    if (*_format_it < 0 || *_format_it > (r + 1)) // strict-error {{'_format_it' does not refer to a template}} mswarn-warning 2{{use of undeclared identifier '_format_it'; unqualified lookup into dependent bases of class template 'positional_parameter_base' is a Microsoft extension}}
      r += 1;
    r += fn_tmpl<int>(42); // mswarn-warning {{use of member 'fn_tmpl' found via unqualified lookup into dependent bases of class templates is a Microsoft extension}}
    return r;
  }
};

int run_stdio(positional_parameter_base<char> &p) {
  return p.check(); // strict-note {{in instantiation of member function}} mswarn-note {{in instantiation of member function}}
}

// 3. Non-type template arguments (get<0>(x), fn_tmpl<sizeof(T)>(x)) and
// qualified calls inside class templates with dependent bases.
namespace adl_ns {
struct Tag { int val; };
template <int I> int get(Tag t) { return t.val + I; }
template <unsigned long long N> int nt_tmpl(Tag t) { return t.val + (int)N; }
}
struct BaseWithNT {
  template <int I> int mem_get(int x) { return x + I; } // mswarn-note {{must qualify identifier to find this declaration in dependent base class}}
};
template <typename T>
struct DerivedNT : T {
  int f_mem(int x) { return mem_get<0>(x); } // mswarn-warning {{use of member 'mem_get' found via unqualified lookup into dependent bases of class templates is a Microsoft extension}}
  int f_qual(adl_ns::Tag x) { return adl_ns::get<0>(x); }
#ifdef MS_CXX20
  int f_adl(adl_ns::Tag x) { return get<0>(x) + nt_tmpl<sizeof(T)>(x); }
  static int f_static(adl_ns::Tag x) { return get<0>(x); }
#endif
};
int run_nt() {
  DerivedNT<BaseWithNT> d;
  int r = d.f_mem(1) + d.f_qual({2}); // mswarn-note {{in instantiation of member function}}
#ifdef MS_CXX20
  r += d.f_adl({3}) + DerivedNT<BaseWithNT>::f_static({4});
#endif
  return r;
}

// ms-no-diagnostics
