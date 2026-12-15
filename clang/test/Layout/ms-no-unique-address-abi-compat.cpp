// RUN: %clang_cc1 -triple x86_64-windows-msvc -std=c++20 -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple x86_64-windows-msvc -std=c++20 -fclang-abi-compat=23 -DABI23 -fsyntax-only -verify %s
// expected-no-diagnostics

struct A {};
struct A3 {
  [[msvc::no_unique_address]] A a;
};

struct WrapNested {
  [[msvc::no_unique_address]] A3 a;
  int i;
};

struct A4 {
  [[msvc::no_unique_address]] A3 a;
};

struct WrapWrapNested {
  [[msvc::no_unique_address]] A4 a;
  int i;
};

#ifdef ABI23
static_assert(sizeof(WrapNested) == 8);
static_assert(__builtin_offsetof(WrapNested, i) == 4);
static_assert(!__is_empty(A4));
static_assert(sizeof(WrapWrapNested) == 8);
static_assert(__builtin_offsetof(WrapWrapNested, i) == 4);
#else
static_assert(sizeof(WrapNested) == 4);
static_assert(__builtin_offsetof(WrapNested, i) == 0);
static_assert(__is_empty(A4));
static_assert(sizeof(WrapWrapNested) == 4);
static_assert(__builtin_offsetof(WrapWrapNested, i) == 0);
#endif
