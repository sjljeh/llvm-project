// Verify MSVC /W3 /WX parity for C and C++ under clang-cl:
// - Command-line /D redefinitions of predefined macros do not warn.
// - #pragma intrinsic / #pragma function for MSVC SIMD intrinsics do not warn.
// - Keyword __stdcall on variadic functions is silently promoted to __cdecl.
// - printf/scanf treat 32-bit int and long as interchangeable on Windows.
// - Non-MSVC /W3 warnings are suppressed while genuine MSVC /W3 warnings remain.

// RUN: %clang_cl -m32 /W3 /WX /Zs /TC /D_M_IX86=600 /D_WIN32=1 /DFOO=1 /DFOO=2 -- %s
// RUN: %clang_cl -m64 /W3 /WX /Zs /TC /D_M_AMD64=100 /D_M_X64=100 -- %s
// RUN: %clang_cl -m32 /W3 /WX /Zs /TP /D_M_IX86=600 -- %s
// RUN: %clang_cl -m32 /W3 /Zs /TC /DCHECK_GENUINE_W3 -Xclang -verify -- %s
// RUN: %clang_cl -m32 /W3 /WX /wd4532 /Zs /TC /DCHECK_SEH_WD -- %s

#pragma intrinsic(_m_empty, _mm_add_ps, _mm256_add_ps, _mm512_add_ps)
#pragma function(_m_empty, _mm_add_ps)

#pragma pack(push, 1)
struct PackedStruct {
  char c;
  int x;
};

#pragma optimize("gt", on)
#pragma unknown_msvc_pragma(1)

int __stdcall varargs_stdcall(const char *fmt, ...);

int printf(const char *, ...);
int scanf(const char *, ...);

void test_format(int i, unsigned u, long l, unsigned long ul, short s,
                 unsigned short us) {
  printf("%u %d %lu %ld %x %ld %lu", ul, l, u, i, l, s, us);
  scanf("%u %lu %d %ld", &ul, &u, &l, &i);
}

static void unused_helper(void) {}

int test_w3_silent_c(int a, int b, long *lp, signed char sc, unsigned ux) {
  struct { int arr[2]; } nested = { 1, 2 };
  int cond;
  if (cond = a)
    a = (b, cond);
  if (sc == 255 || ux >= 0)
    a = nested.arr[0];
#ifndef __cplusplus
  {
    unsigned long *ulp = lp;
    (void)ulp;
  }
#else
  (void)lp;
#endif
  {
    int maybe;
    if (a)
      maybe = 1;
    a += maybe;
  }
  return a;
}

#ifndef __cplusplus
int kr_func(x)
int x;
{
  return x;
}
#else
struct EmptyC {};
extern "C" {
struct ExternCEmpty {};
}

struct Reorder {
  int a, b;
  Reorder() : b(1), a(2) {}
};

struct Base {
  virtual void f(int);
  virtual void g();
};
struct Derived : Base {
  virtual void f(double);
  void f(int) override;
  void g();
};

char *test_writable_strings(void) { return "hello"; }
#endif

#ifdef CHECK_GENUINE_W3
#define LOCAL_REDEF 1 // expected-note {{previous definition is here}}
#define LOCAL_REDEF 2 // expected-warning {{'LOCAL_REDEF' macro redefined}}

int missing_return(int c) {
  if (c)
    return 1;
} // expected-warning {{non-void function does not return a value in all control paths}}

int seh_finally_jump(void) {
  __try {
  } __finally {
    return 1; // expected-warning {{jump out of __finally block has undefined behavior}}
  }
  return 0;
}

void bad_format(long long ll) {
  printf("%d", ll); // expected-warning {{format specifies type 'int' but the argument has type 'long long'}}
}
#endif

#ifdef CHECK_SEH_WD
int seh_finally_jump_suppressed(void) {
  __try {
  } __finally {
    return 1;
  }
  return 0;
}
#endif
