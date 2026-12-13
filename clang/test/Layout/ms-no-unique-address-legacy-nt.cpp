// RUN: %clang_cc1 -triple ia64-pc-windows-msvc -std=c++17 -fms-extensions -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -std=c++17 -fms-extensions -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple powerpcle-pc-windows-msvc -std=c++17 -fms-extensions -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple mipsel-pc-windows-msvc -std=c++17 -fms-extensions -fsyntax-only -verify %s
// expected-no-diagnostics

// These targets use Microsoft record layout too. libc++ selects this spelling
// through __has_cpp_attribute; ignoring it breaks short-string layout and
// wrappers containing empty comparators.
static_assert(__has_cpp_attribute(msvc::no_unique_address));

struct Empty {};
struct EmptyWrapper {
  [[msvc::no_unique_address]] Empty value;
};
static_assert(__is_empty(EmptyWrapper));

struct ShortString {
  unsigned char size;
  [[msvc::no_unique_address]] Empty padding;
  char data[23];
};
static_assert(sizeof(ShortString) == 24);
static_assert(__builtin_offsetof(ShortString, data) == 1);

struct __declspec(empty_bases) EmptyBases : Empty {};
static_assert(__is_empty(EmptyBases));
