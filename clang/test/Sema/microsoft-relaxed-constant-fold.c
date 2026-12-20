// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple x86_64-pc-windows-msvc -std=c11 -Wall -Werror -Wvla -Wgnu-folding-constant %s
// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple x86_64-pc-windows-msvc -std=c11 -Wall -Werror -Wvla -Wgnu-folding-constant -fexperimental-new-constant-interpreter %s
// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple i686-pc-windows-msvc -std=c11 -Wall -Werror -Wvla -Wgnu-folding-constant %s
// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple i686-pc-windows-msvc -std=c11 -Wall -Werror -Wvla -Wgnu-folding-constant -fexperimental-new-constant-interpreter %s
// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple x86_64-pc-windows-msvc -std=gnu89 -Wall -Werror -Wvla -Wgnu-folding-constant %s
// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple x86_64-pc-windows-msvc -std=c99 -Wall -Werror -Wvla -Wgnu-folding-constant %s
// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple x86_64-pc-windows-msvc -std=c23 -Wall -Werror -Wvla -Wgnu-folding-constant %s
// RUN: %clang_cc1 -fsyntax-only -verify=warn -fms-compatibility -triple x86_64-pc-windows-msvc -std=c11 -Wrelaxed-constant-fold -DCHECK_WARNINGS %s
// RUN: %clang_cc1 -fsyntax-only -verify=warn -fms-compatibility -triple x86_64-pc-windows-msvc -std=c11 -Wrelaxed-constant-fold -DCHECK_WARNINGS -fexperimental-new-constant-interpreter %s
// RUN: %clang_cc1 -fsyntax-only -verify=err -fms-compatibility -triple x86_64-pc-windows-msvc -std=c11 -DCHECK_ERRORS %s
// RUN: %clang_cc1 -fsyntax-only -verify=err -fms-compatibility -triple x86_64-pc-windows-msvc -std=c11 -DCHECK_ERRORS -fexperimental-new-constant-interpreter %s
// RUN: %clang_cc1 -fsyntax-only -verify=noms -triple x86_64-pc-windows-msvc -std=c11 -DCHECK_NOMS %s

typedef long LONG;
typedef unsigned char BYTE, *LPBYTE;
#if defined(_WIN64)
typedef long long LONG_PTR;
typedef unsigned long long SIZE_T;
#else
typedef long LONG_PTR;
typedef unsigned int SIZE_T;
#endif

#define FIELD_OFFSET(type, field) ((LONG)(LONG_PTR)&(((type *)0)->field))
#define FIELD_OFFSET_NULL(type, field) ((LONG)(LONG_PTR)&(((type *)(void *)0)->field))
#define OFFSETOF_C(type, field) ((SIZE_T)&(((type *)0)->field))
#define OFFSETOF_VOIDPTR(type, field) ((SIZE_T)(void *)&(((type *)0)->field))
#define OFFSETOF_CHARPTR(type, field) ((SIZE_T)(char *)&(((type *)0)->field))
#define CCSIZEOF_STRUCT(structname, member) \
  (((int)((LPBYTE)(&((structname *)0)->member) - ((LPBYTE)((structname *)0)))) + \
   (int)sizeof(((structname *)0)->member))
#define C_ASSERT_FN(e) extern char (*__C_ASSERT__(void))[sizeof(char[1 - 2 * !(e)])]
#define C_ASSERT_TD(name, e) typedef char name[(e) ? 1 : -1]

struct Inner {
  short s;
  int x;
};

struct S {
  int a;
  struct Inner inner;
  volatile int v;
  union {
    int u1;
    char u2[8];
  };
  int b;
};

#pragma pack(push, 1)
struct Packed {
  char c;
  int i;
  short s;
};
#pragma pack(pop)

extern struct S g_s;
extern int g_arr[4];
extern int g_x;

#if !defined(CHECK_WARNINGS) && !defined(CHECK_ERRORS) && !defined(CHECK_NOMS)
// ok-no-diagnostics

// C_ASSERT function-return and typedef forms at file scope.
C_ASSERT_FN(FIELD_OFFSET(struct S, a) == 0);
C_ASSERT_FN(FIELD_OFFSET(struct S, inner.s) == 4);
C_ASSERT_FN(FIELD_OFFSET(struct S, inner.x) == 8);
C_ASSERT_FN(FIELD_OFFSET(struct S, v) == 12);
C_ASSERT_FN(FIELD_OFFSET(struct S, u1) == 16);
C_ASSERT_FN(FIELD_OFFSET(struct S, b) == 24);
C_ASSERT_FN(FIELD_OFFSET_NULL(struct S, b) == 24);
C_ASSERT_FN(OFFSETOF_C(struct S, b) == 24);
C_ASSERT_FN(OFFSETOF_VOIDPTR(struct S, b) == 24);
C_ASSERT_FN(OFFSETOF_CHARPTR(struct S, b) == 24);
C_ASSERT_FN(CCSIZEOF_STRUCT(struct S, a) == 4);
C_ASSERT_FN(CCSIZEOF_STRUCT(struct S, b) == 28);
C_ASSERT_FN(((int)((char *)&((struct S *)0)->b - (char *)0)) == 24);
C_ASSERT_FN(((int)((char *)&((struct S *)0)->b - (char *)&((struct S *)0)->a)) == 24);
C_ASSERT_FN(((int)(&((struct S *)0)->b - &((struct S *)0)->a)) == 6);
C_ASSERT_FN((&((struct S *)0)->b > &((struct S *)0)->a));
C_ASSERT_FN(((char *)&((struct S *)0)->a == (char *)0));
C_ASSERT_FN(((char *)0 == (char *)0));
C_ASSERT_FN(((char *)0 - (char *)0) == 0);
C_ASSERT_FN(FIELD_OFFSET(struct Packed, c) == 0);
C_ASSERT_FN(FIELD_OFFSET(struct Packed, i) == 1);
C_ASSERT_FN(FIELD_OFFSET(struct Packed, s) == 5);
C_ASSERT_FN(CCSIZEOF_STRUCT(struct Packed, i) == 5);

C_ASSERT_TD(td_fo, FIELD_OFFSET(struct S, b) == 24);
C_ASSERT_TD(td_cc, CCSIZEOF_STRUCT(struct S, b) == 28);
C_ASSERT_TD(td_of, OFFSETOF_CHARPTR(struct S, b) == 24);

// Struct member arrays, global arrays, bitfields, enums, static initializers.
struct MemberArr {
  char buf1[FIELD_OFFSET(struct S, b)];
  char buf2[CCSIZEOF_STRUCT(struct S, b)];
  int bf : FIELD_OFFSET(struct S, inner.s);
};

char g_buf1[FIELD_OFFSET(struct S, b)];
char g_buf2[CCSIZEOF_STRUCT(struct S, b)];
LONG g_init1 = FIELD_OFFSET(struct S, b);
LONG g_init2 = FIELD_OFFSET_NULL(struct S, b);
int g_init3 = CCSIZEOF_STRUCT(struct S, b);

enum E {
  E_FO = FIELD_OFFSET(struct S, b),
  E_CC = CCSIZEOF_STRUCT(struct S, b),
  E_SZ = (int)sizeof(char[FIELD_OFFSET(struct S, b)]),
  E_SZ_CC = (int)sizeof(char[CCSIZEOF_STRUCT(struct S, b)])
};

int switch_and_local(int x) {
  C_ASSERT_FN(FIELD_OFFSET(struct S, b) == 24);
  C_ASSERT_TD(local_td, CCSIZEOF_STRUCT(struct S, b) == 28);
  (void)sizeof(local_td);

  char local_buf[FIELD_OFFSET(struct S, b)];
  enum { LocalBufSz = (int)sizeof(local_buf) };
  C_ASSERT_FN(LocalBufSz == 24);

  switch (x) {
  case FIELD_OFFSET(struct S, b):
    return 1;
  case CCSIZEOF_STRUCT(struct S, b):
    return 2;
  default:
    return LocalBufSz;
  }
}

#if __STDC_VERSION__ >= 201112L
_Static_assert(FIELD_OFFSET(struct S, b) == 24, "");
_Static_assert(CCSIZEOF_STRUCT(struct S, b) == 28, "");
_Static_assert(OFFSETOF_CHARPTR(struct S, b) == 24, "");
int g_desig[32] = { [FIELD_OFFSET(struct S, b)] = 1, [CCSIZEOF_STRUCT(struct S, b)] = 2 };
#endif

#elif defined(CHECK_WARNINGS)

typedef char w1[(FIELD_OFFSET(struct S, b) == 24) ? 1 : -1];
// warn-warning@-1 {{folding constant expression that takes field address of null pointer is a Microsoft extension}}
// warn-warning@-2 {{folding constant expression involving cast that performs the conversions of a reinterpret_cast is a Microsoft extension}}

typedef char w2[(CCSIZEOF_STRUCT(struct S, b) == 28) ? 1 : -1];
// warn-warning@-1 {{folding constant expression that takes field address of null pointer is a Microsoft extension}}
// warn-warning@-2 2{{folding constant expression involving cast that performs the conversions of a reinterpret_cast is a Microsoft extension}}

#elif defined(CHECK_ERRORS)

// Failing C_ASSERT inside a function body must be diagnosed at compile time,
// not silently compiled as a runtime VLA.
void failing_local_assert(void) {
  C_ASSERT_TD(bad_local, FIELD_OFFSET(struct S, b) == 999); // err-error {{'bad_local' declared as an array with a negative size}}
  C_ASSERT_FN(CCSIZEOF_STRUCT(struct S, b) == 999); // err-error {{array size is negative}}
}

// Non-null / object-based / invalid expressions must remain rejected.
C_ASSERT_FN(((LONG_PTR)&g_s) != 0); // err-error {{function declaration cannot have variably modified type}}
C_ASSERT_FN(((int)((char *)&g_s.b - (char *)&g_s)) == 24); // err-error {{function declaration cannot have variably modified type}}
C_ASSERT_FN((&g_arr[3] - &g_arr[1]) == 2); // err-error {{function declaration cannot have variably modified type}}
C_ASSERT_FN(&g_x == &g_x); // err-error {{function declaration cannot have variably modified type}}
C_ASSERT_FN(((struct S *)0)->b == 0); // err-error {{function declaration cannot have variably modified type}}
C_ASSERT_FN(((LONG_PTR)((char *)1 + 4)) == 5); // err-error {{function declaration cannot have variably modified type}}

#elif defined(CHECK_NOMS)

// Without -fms-compatibility, null-pointer FIELD_OFFSET and CCSIZEOF_STRUCT
// are not standard C ICEs.
C_ASSERT_FN(FIELD_OFFSET(struct S, b) == 24); // noms-error {{function declaration cannot have variably modified type}}
C_ASSERT_FN(CCSIZEOF_STRUCT(struct S, b) == 28); // noms-error {{function declaration cannot have variably modified type}}

#endif
