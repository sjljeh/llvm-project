// RUN: %clang_cc1 -triple x86_64-windows-msvc -std=c++20 -Wno-invalid-offsetof -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple x86_64-windows-msvc -std=c++20 -Wno-invalid-offsetof -fclang-abi-compat=23 -DABI23 -fsyntax-only -verify %s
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

struct BitfieldLead {
  int bf : 1;
  [[msvc::no_unique_address]] A a;
};

#ifdef ABI23
static_assert(__builtin_offsetof(BitfieldLead, a) == 0);
static_assert(sizeof(BitfieldLead) == 4);
#else
static_assert(__builtin_offsetof(BitfieldLead, a) == 4);
static_assert(sizeof(BitfieldLead) == 8);
#endif

struct BitfieldLeadInt {
  int bf : 3;
  [[msvc::no_unique_address]] A a;
  int x;
};

#ifdef ABI23
static_assert(__builtin_offsetof(BitfieldLeadInt, a) == 0);
static_assert(__builtin_offsetof(BitfieldLeadInt, x) == 4);
static_assert(sizeof(BitfieldLeadInt) == 8);
#else
static_assert(__builtin_offsetof(BitfieldLeadInt, a) == 4);
static_assert(__builtin_offsetof(BitfieldLeadInt, x) == 8);
static_assert(sizeof(BitfieldLeadInt) == 12);
#endif

struct NonConsecutiveSameEmpty {
  [[msvc::no_unique_address]] A a;
  int x;
  [[msvc::no_unique_address]] A b;
  int y;
  [[msvc::no_unique_address]] A c;
};

#ifdef ABI23
static_assert(__builtin_offsetof(NonConsecutiveSameEmpty, b) == 1);
static_assert(__builtin_offsetof(NonConsecutiveSameEmpty, c) == 2);
static_assert(sizeof(NonConsecutiveSameEmpty) == 8);
#else
static_assert(__builtin_offsetof(NonConsecutiveSameEmpty, b) == 4);
static_assert(__builtin_offsetof(NonConsecutiveSameEmpty, c) == 8);
static_assert(sizeof(NonConsecutiveSameEmpty) == 12);
#endif

struct BaseA {
  [[msvc::no_unique_address]] A a;
  int x;
};
struct DerivedSameEmpty : BaseA {
  [[msvc::no_unique_address]] A a2;
};

#ifdef ABI23
static_assert(__builtin_offsetof(DerivedSameEmpty, a2) == 0);
#else
static_assert(__builtin_offsetof(DerivedSameEmpty, a2) == 4);
#endif
