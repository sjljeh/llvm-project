// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.33 -std=c++17 -fsyntax-only -verify=ms %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.33 -std=c++17 -fexperimental-new-constant-interpreter -fsyntax-only -verify=ms %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.33 -std=c++17 -pedantic-errors -fsyntax-only -verify=ped %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.33 -std=c++17 -Wno-c++11-narrowing -Wno-constant-conversion -Wno-literal-conversion -fsyntax-only -verify=nowarn %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -std=c++17 -fsyntax-only -verify=std %s

struct Buffers {
  const char *p;
  unsigned long long sz;
};
struct SmallRect {
  short x;
  short y;
};
struct Outer {
  SmallRect r;
  unsigned long flags;
};
struct NonAgg {
  short s;
  NonAgg(short x) : s(x) {}
};

// Aggregate and array variable list-initialization: warning in MSVCCompat
// (matching MSVC C4838), suppressible via -Wno-c++11-narrowing (/wd4838).
void test_aggregate_vars(const char *drive, int a, int b, double d) {
  Buffers bufs = { drive, drive ? 3 : 0 };
  // ms-warning@-1 {{non-constant-expression cannot be narrowed from type 'int' to 'unsigned long long'}} ms-note@-1 {{insert an explicit cast}}
  // ped-error@-2 {{non-constant-expression cannot be narrowed from type 'int' to 'unsigned long long'}} ped-note@-2 {{insert an explicit cast}}
  // std-error@-3 {{non-constant-expression cannot be narrowed from type 'int' to 'unsigned long long'}} std-note@-3 {{insert an explicit cast}}

  SmallRect sr = { a, b };
  // ms-warning@-1 2 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} ms-note@-1 2 {{insert an explicit cast}}
  // ped-error@-2 2 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} ped-note@-2 2 {{insert an explicit cast}}
  // std-error@-3 2 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} std-note@-3 2 {{insert an explicit cast}}

  char c[] = { 255, 0 };
  // ms-warning@-1 {{constant expression evaluates to 255 which cannot be narrowed to type 'char'}} ms-note@-1 {{insert an explicit cast}}
  // ms-warning@-2 {{implicit conversion from 'int' to 'char' changes value from 255 to -1}}
  // ped-error@-3 {{constant expression evaluates to 255 which cannot be narrowed to type 'char'}} ped-note@-3 {{insert an explicit cast}}
  // ped-warning@-4 {{implicit conversion from 'int' to 'char' changes value from 255 to -1}}
  // std-error@-5 {{constant expression evaluates to 255 which cannot be narrowed to type 'char'}} std-note@-5 {{insert an explicit cast}}
  // std-warning@-6 {{implicit conversion from 'int' to 'char' changes value from 255 to -1}}

  unsigned long u[] = { -1 };
  // ms-warning@-1 {{constant expression evaluates to -1 which cannot be narrowed to type 'unsigned long'}} ms-note@-1 {{insert an explicit cast}}
  // ped-error@-2 {{constant expression evaluates to -1 which cannot be narrowed to type 'unsigned long'}} ped-note@-2 {{insert an explicit cast}}
  // std-error@-3 {{constant expression evaluates to -1 which cannot be narrowed to type 'unsigned long'}} std-note@-3 {{insert an explicit cast}}

  Outer o = { { a, b }, -1 };
  // ms-warning@-1 2 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} ms-note@-1 2 {{insert an explicit cast}}
  // ms-warning@-2 {{constant expression evaluates to -1 which cannot be narrowed to type 'unsigned long'}} ms-note@-2 {{insert an explicit cast}}
  // ped-error@-3 2 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} ped-note@-3 2 {{insert an explicit cast}}
  // ped-error@-4 {{constant expression evaluates to -1 which cannot be narrowed to type 'unsigned long'}} ped-note@-4 {{insert an explicit cast}}
  // std-error@-5 2 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} std-note@-5 2 {{insert an explicit cast}}
  // std-error@-6 {{constant expression evaluates to -1 which cannot be narrowed to type 'unsigned long'}} std-note@-6 {{insert an explicit cast}}

  int f_arr[] = { d, 1.5 };
  // ms-warning@-1 2 {{type 'double' cannot be narrowed to 'int'}} ms-note@-1 2 {{insert an explicit cast}}
  // ms-warning@-2 {{implicit conversion from 'double' to 'int' changes value from 1.5 to 1}}
  // ped-error@-3 2 {{type 'double' cannot be narrowed to 'int'}} ped-note@-3 2 {{insert an explicit cast}}
  // ped-warning@-4 {{implicit conversion from 'double' to 'int' changes value from 1.5 to 1}}
  // std-error@-5 2 {{type 'double' cannot be narrowed to 'int'}} std-note@-5 2 {{insert an explicit cast}}
  // std-warning@-6 {{implicit conversion from 'double' to 'int' changes value from 1.5 to 1}}

  (void)bufs; (void)sr; (void)c; (void)u; (void)o; (void)f_arr;
}

// Non-aggregate / scalar / temporary / ctor narrowing remains an error
// (matching MSVC C2397 / C2398), unless -Wno-c++11-narrowing is passed.
void test_non_aggregate_errors(int a, double d) {
  short x = { a };
  // ms-error@-1 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} ms-note@-1 {{insert an explicit cast}}
  // ped-error@-2 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} ped-note@-2 {{insert an explicit cast}}
  // std-error@-3 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} std-note@-3 {{insert an explicit cast}}

  int y = { d };
  // ms-error@-1 {{type 'double' cannot be narrowed to 'int'}} ms-note@-1 {{insert an explicit cast}}
  // ped-error@-2 {{type 'double' cannot be narrowed to 'int'}} ped-note@-2 {{insert an explicit cast}}
  // std-error@-3 {{type 'double' cannot be narrowed to 'int'}} std-note@-3 {{insert an explicit cast}}

  NonAgg n = { a };
  // ms-error@-1 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} ms-note@-1 {{insert an explicit cast}}
  // ped-error@-2 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} ped-note@-2 {{insert an explicit cast}}
  // std-error@-3 {{non-constant-expression cannot be narrowed from type 'int' to 'short'}} std-note@-3 {{insert an explicit cast}}

  (void)x; (void)y; (void)n;
}

// SFINAE narrowing must still fail (both scalar and aggregate list-init).
template <class T> auto check_narrow(int) -> decltype(T{-1}, char());
template <class T> int check_narrow(...);
static_assert(sizeof(check_narrow<unsigned>(0)) == sizeof(int), "");

template <class T> struct AggWrap { T v; };
template <class T> auto check_agg_narrow(int) -> decltype(AggWrap<T>{-1}, char());
template <class T> int check_agg_narrow(...);
static_assert(sizeof(check_agg_narrow<unsigned>(0)) == sizeof(int), "");

// MSVC FIELD_OFFSET null-pointer offset expressions fold as constants inside
// C++11 narrowing checks: in-range offsets produce zero warnings while
// out-of-range offsets still diagnose narrowing.
#define FIELD_OFFSET(type, field) ((long)(long long)&(((type *)0)->field))
struct FieldOffTest {
  int a;
  short b;
  int c;
};
struct BigFieldOffTest {
  char pad[300];
  int x;
};
struct OffsetHolder {
  unsigned short off16;
  unsigned char off8;
};
void test_field_offset_narrowing() {
  OffsetHolder ok = { FIELD_OFFSET(FieldOffTest, b),
                      FIELD_OFFSET(FieldOffTest, c) };
  // std-error@-2 {{non-constant-expression cannot be narrowed from type 'long' to 'unsigned short'}} std-note@-2 {{insert an explicit cast}}
  // std-error@-2 {{non-constant-expression cannot be narrowed from type 'long' to 'unsigned char'}} std-note@-2 {{insert an explicit cast}}

  OffsetHolder overflow = { FIELD_OFFSET(BigFieldOffTest, x),
                            FIELD_OFFSET(BigFieldOffTest, x) };
  // ms-warning@-1 {{constant expression evaluates to 300 which cannot be narrowed to type 'unsigned char'}} ms-note@-1 {{insert an explicit cast}}
  // ms-warning@-2 {{implicit conversion from 'long' to 'unsigned char' changes value from 300 to 44}}
  // ped-error@-3 {{constant expression evaluates to 300 which cannot be narrowed to type 'unsigned char'}} ped-note@-3 {{insert an explicit cast}}
  // ped-warning@-4 {{implicit conversion from 'long' to 'unsigned char' changes value from 300 to 44}}
  // std-error@-6 {{non-constant-expression cannot be narrowed from type 'long' to 'unsigned short'}} std-note@-6 {{insert an explicit cast}}
  // std-error@-6 {{non-constant-expression cannot be narrowed from type 'long' to 'unsigned char'}} std-note@-6 {{insert an explicit cast}}
  // std-warning@-7 {{implicit conversion from 'long' to 'unsigned char' changes value from 300 to 44}}

  float f_ok = { FIELD_OFFSET(FieldOffTest, c) };
  // std-error@-1 {{non-constant-expression cannot be narrowed from type 'long' to 'float'}} std-note@-1 {{insert an explicit cast}}
  (void)ok; (void)overflow; (void)f_ok;
}

// nowarn-no-diagnostics
