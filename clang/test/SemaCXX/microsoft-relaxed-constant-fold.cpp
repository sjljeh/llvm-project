// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple x86_64-pc-windows-msvc -std=c++20 -Wall -Werror -Wvla %s
// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple x86_64-pc-windows-msvc -std=c++20 -Wall -Werror -Wvla -fexperimental-new-constant-interpreter %s
// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple x86_64-pc-windows-msvc -std=c++98 -Wall -Werror -Wvla %s
// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple x86_64-pc-windows-msvc -std=c++98 -Wall -Werror -Wvla -fexperimental-new-constant-interpreter %s
// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple x86_64-pc-windows-msvc -std=c++26 -Wall -Werror -Wvla -Wrelaxed-constant-fold -DCHECK_CXX26 %s
// RUN: %clang_cc1 -fsyntax-only -verify=ok -fms-compatibility -triple x86_64-pc-windows-msvc -std=c++26 -Wall -Werror -Wvla -Wrelaxed-constant-fold -DCHECK_CXX26 -fexperimental-new-constant-interpreter %s
// RUN: %clang_cc1 -fsyntax-only -verify=warn -fms-compatibility -triple x86_64-pc-windows-msvc -std=c++20 -Wrelaxed-constant-fold -DCHECK_WARNINGS %s
// RUN: %clang_cc1 -fsyntax-only -verify=warn -fms-compatibility -triple x86_64-pc-windows-msvc -std=c++20 -Wrelaxed-constant-fold -DCHECK_WARNINGS -fexperimental-new-constant-interpreter %s
// RUN: %clang_cc1 -fsyntax-only -verify=err -fms-compatibility -triple x86_64-pc-windows-msvc -std=c++20 -DCHECK_ERRORS %s
// RUN: %clang_cc1 -fsyntax-only -verify=err -fms-compatibility -triple x86_64-pc-windows-msvc -std=c++20 -DCHECK_ERRORS -fexperimental-new-constant-interpreter %s

typedef long LONG;
typedef __int64 LONG_PTR;
typedef unsigned __int64 SIZE_T;
typedef unsigned char BYTE, *LPBYTE;

#define FIELD_OFFSET(type, field) ((LONG)(LONG_PTR)&(((type *)0)->field))
#define FIELD_OFFSET_NULL(type, field) ((LONG)(LONG_PTR)&(((type *)(void *)0)->field))
#define OFFSETOF_MSVC_CPP(s, m) ((SIZE_T)&reinterpret_cast<char const volatile & >((((s *)0)->m)))
#define OFFSETOF_CSTYLE_REF(s, m) ((SIZE_T)&(char const volatile &)(((s *)0)->m))
#define OFFSETOF_CHARPTR(s, m) ((SIZE_T)(char *)&(((s *)0)->m))
#define CCSIZEOF_STRUCT(structname, member) \
  (((int)((LPBYTE)(&((structname *)0)->member) - ((LPBYTE)((structname *)0)))) + \
   (int)sizeof(((structname *)0)->member))
#define C_ASSERT_FN(e) extern char (*__C_ASSERT__(void))[sizeof(char[1 - 2 * !(e)])]
#define C_ASSERT_TD(name, e) typedef char name[(e) ? 1 : -1]

struct S {
  int a;
  int b;
};

struct Base1 { int b1; };
struct Base2 { int b2; };
struct Derived : Base1, Base2 { int d; };

struct Mid1 : Base1 { int m1; };
struct Mid2 : Base2 { int m2; };
struct GrandDerived : Mid1, Mid2 { int g; };

struct VDerived : virtual Base1 { int vd; };
struct MidV : virtual Base1 { int mv; };
struct MultiHopV : Base2, MidV { int mh; };
struct A { double d; int z; };
struct Wrapper { A a; };

extern S g_s;

#if defined(CHECK_CXX26)
// ok-no-diagnostics
// Standard C++26 static_cast<T*>(static_cast<void*>(nullptr)) must succeed
// in SFINAE and emit no -Wrelaxed-constant-fold warning in both evaluators.
template <int *P> struct PtrHolder { static constexpr bool ok = true; };
template <typename T, typename = PtrHolder<static_cast<T *>(static_cast<void *>(nullptr))>>
constexpr bool can_cast_null_via_void(int) { return true; }
template <typename T>
constexpr bool can_cast_null_via_void(...) { return false; }
static_assert(can_cast_null_via_void<int>(0));
constexpr int *cxx26_null_p = static_cast<int *>(static_cast<void *>(nullptr));
static_assert(cxx26_null_p == nullptr);

#elif !defined(CHECK_WARNINGS) && !defined(CHECK_ERRORS)
// ok-no-diagnostics

C_ASSERT_FN(FIELD_OFFSET(S, a) == 0);
C_ASSERT_FN(FIELD_OFFSET(S, b) == 4);
C_ASSERT_FN(FIELD_OFFSET_NULL(S, b) == 4);
C_ASSERT_FN(OFFSETOF_MSVC_CPP(S, b) == 4);
C_ASSERT_FN(OFFSETOF_CSTYLE_REF(S, b) == 4);
C_ASSERT_FN(OFFSETOF_CHARPTR(S, b) == 4);
C_ASSERT_FN(CCSIZEOF_STRUCT(S, a) == 4);
C_ASSERT_FN(CCSIZEOF_STRUCT(S, b) == 8);
C_ASSERT_FN(((int)((char *)&((S *)0)->b - (char *)0)) == 4);
C_ASSERT_FN(((int)((char *)&((S *)0)->b - (char *)&((S *)0)->a)) == 4);

// Multiple and multi-level inheritance field offsets vs null DerivedToBase cast.
C_ASSERT_FN(FIELD_OFFSET(Derived, b1) == 0);
C_ASSERT_FN(FIELD_OFFSET(Derived, b2) == 4);
C_ASSERT_FN(CCSIZEOF_STRUCT(Derived, b2) == 8);
C_ASSERT_FN(FIELD_OFFSET(GrandDerived, b2) == 8);
C_ASSERT_FN(FIELD_OFFSET(GrandDerived, m2) == 12);
C_ASSERT_FN(((LONG)(LONG_PTR)(Base2 *)(Derived *)0) == 0);

C_ASSERT_TD(td_cc, CCSIZEOF_STRUCT(S, b) == 8);
C_ASSERT_TD(td_of, OFFSETOF_MSVC_CPP(S, b) == 4);

template <int N> struct TplInt {};
TplInt<CCSIZEOF_STRUCT(S, b)> ti_cc;
TplInt<OFFSETOF_MSVC_CPP(S, b)> ti_of;
TplInt<FIELD_OFFSET(Derived, b2)> ti_mi;

template <typename T>
void check_tpl() {
  C_ASSERT_FN(FIELD_OFFSET(T, b) == 4);
  C_ASSERT_FN(CCSIZEOF_STRUCT(T, b) == 8);
  C_ASSERT_FN(OFFSETOF_MSVC_CPP(T, b) == 4);
}
void instantiate() { check_tpl<S>(); }

// SFINAE must still reject relaxed constant folds (both C++98 and C++20).
template <class T> char sfinae_fo(int (*)[FIELD_OFFSET(T, b)]);
template <class T> long sfinae_fo(...);
C_ASSERT_FN(sizeof(sfinae_fo<S>(0)) == sizeof(long));

template <class T> char sfinae_cc(int (*)[CCSIZEOF_STRUCT(T, b)]);
template <class T> long sfinae_cc(...);
C_ASSERT_FN(sizeof(sfinae_cc<S>(0)) == sizeof(long));

#if __cplusplus >= 201103L
static_assert(FIELD_OFFSET_NULL(S, b) == 4, "");
static_assert(OFFSETOF_MSVC_CPP(S, b) == 4, "");
static_assert(OFFSETOF_CSTYLE_REF(S, b) == 4, "");
static_assert(OFFSETOF_CHARPTR(S, b) == 4, "");
static_assert(CCSIZEOF_STRUCT(S, b) == 8, "");
static_assert(FIELD_OFFSET(Derived, b2) == 4, "");
static_assert(CCSIZEOF_STRUCT(Derived, b2) == 8, "");
static_assert(FIELD_OFFSET(GrandDerived, b2) == 8, "");
static_assert(((LONG)(LONG_PTR)(Base2 *)(Derived *)0) == 0, "");
static_assert((SIZE_T)&reinterpret_cast<S &>(((A *)0)->z).b == 12, "");
static_assert((SIZE_T)&reinterpret_cast<S &>(((Wrapper *)0)->a).b == 4, "");

// In C++20 without delayed template parsing (/permissive-), relaxed
// FIELD_OFFSET / (LONG_PTR)(void*)0 must NOT act as null pointer constants.
int pick_npc(int *);
char pick_npc(double);
static_assert(sizeof(pick_npc(FIELD_OFFSET(S, a))) == sizeof(char), "");
static_assert(sizeof(pick_npc((LONG_PTR)(void *)0)) == sizeof(char), "");

template <class T, int = CCSIZEOF_STRUCT(S, b)> char probe_cc(int);
template <class> long probe_cc(...);
static_assert(sizeof(probe_cc<int>(0)) == sizeof(long), "");

template <class T, SIZE_T = OFFSETOF_MSVC_CPP(S, b)> char probe_of(int);
template <class> long probe_of(...);
static_assert(sizeof(probe_of<int>(0)) == sizeof(long), "");

template <class T, LONG = FIELD_OFFSET_NULL(S, b)> char probe_null(int);
template <class> long probe_null(...);
static_assert(sizeof(probe_null<int>(0)) == sizeof(long), "");
#endif

#elif defined(CHECK_WARNINGS)

constexpr int w_cc = CCSIZEOF_STRUCT(S, b);
// warn-warning@-1 {{folding constant expression that takes field address of null pointer is a Microsoft extension}}
// warn-warning@-2 2{{folding constant expression involving cast that performs the conversions of a reinterpret_cast is a Microsoft extension}}

constexpr SIZE_T w_of = OFFSETOF_MSVC_CPP(S, b);
// warn-warning@-1 {{folding constant expression that takes field address of null pointer is a Microsoft extension}}
// warn-warning@-2 2{{folding constant expression involving cast that performs the conversions of a reinterpret_cast is a Microsoft extension}}

constexpr LONG w_mi = FIELD_OFFSET(Derived, b2);
// warn-warning@-1 {{folding constant expression that takes field address of null pointer is a Microsoft extension}}
// warn-warning@-2 {{folding constant expression involving cast that performs the conversions of a reinterpret_cast is a Microsoft extension}}

#elif defined(CHECK_ERRORS)

// Virtual base offset through null pointer is not a constant expression.
static_assert(FIELD_OFFSET(VDerived, b1) == 0, "");
// err-error@-1 {{static assertion expression is not an integral constant expression}}
// err-note@-2 {{cannot access base class of null pointer}}

static_assert((SIZE_T)&((*(VDerived *)0).b1) == 0, "");
// err-error@-1 {{static assertion expression is not an integral constant expression}}
// err-note@-2 {{dereferencing a null pointer is not allowed in a constant expression}}

static_assert(FIELD_OFFSET(MultiHopV, b1) == 0, "");
// err-error@-1 {{static assertion expression is not an integral constant expression}}
// err-note@-2 {{cannot access base class of null pointer}}

int *err_npc_fo = FIELD_OFFSET(S, a);
// err-error@-1 {{cannot initialize a variable of type 'int *' with an rvalue of type 'LONG'}}
int *err_npc_cast = (LONG_PTR)(void *)0;
// err-error@-1 {{cannot initialize a variable of type 'int *' with an rvalue of type 'LONG_PTR'}}

// Real-object pointer and reference casts remain disallowed in constant expressions.
constexpr void *e_void = reinterpret_cast<void *>(&g_s);
// err-error@-1 {{constexpr variable 'e_void' must be initialized by a constant expression}}
// err-note@-2 {{reinterpret_cast is not allowed in a constant expression}}

constexpr int *e_ptr = reinterpret_cast<int *>(&g_s);
// err-error@-1 {{constexpr variable 'e_ptr' must be initialized by a constant expression}}
// err-note@-2 {{reinterpret_cast is not allowed in a constant expression}}

constexpr SIZE_T e_ref = (SIZE_T)&reinterpret_cast<char const volatile &>(g_s.b);
// err-error@-1 {{constexpr variable 'e_ref' must be initialized by a constant expression}}
// err-note@-2 {{reinterpret_cast is not allowed in a constant expression}}

constexpr int e_sub = (int)((char *)&g_s.b - (char *)&g_s);
// err-error@-1 {{constexpr variable 'e_sub' must be initialized by a constant expression}}
// err-note@-2 {{cast that performs the conversions of a reinterpret_cast is not allowed in a constant expression}}

#endif
