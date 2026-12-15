// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.44 -fsyntax-only -verify -DMSVC_PRE_1952 %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.44 -fsyntax-only -verify -DMSVC_PRE_1952 %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.52 -fsyntax-only -verify -DMSVC_1952_PLUS %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.52 -fsyntax-only -verify -DMSVC_1952_PLUS %s

// expected-no-diagnostics

struct SC { char x[]; };
struct SI { int x[]; };
struct SD { double x[]; };
struct SA { _Alignas(16) int x[]; };
struct SB { char a; int x[]; };
struct ZeroArrC { char x[0]; };
struct ZeroArrI { int x[0]; };
struct ZeroBFC { char : 0; };
struct ZeroBFI { int : 0; };
struct ZeroBFLL { long long : 0; };
struct ZeroBFPlusFam { int : 0; char x[]; };

#ifdef MSVC_PRE_1952
_Static_assert(sizeof(struct SC) == 4, "");
_Static_assert(sizeof(struct SI) == 4, "");
_Static_assert(sizeof(struct SD) == 4, "");
_Static_assert(sizeof(struct SA) == 16, "");
_Static_assert(sizeof(struct SB) == 4, "");
_Static_assert(sizeof(struct ZeroArrC) == 4, "");
_Static_assert(sizeof(struct ZeroArrI) == 4, "");
_Static_assert(sizeof(struct ZeroBFC) == 4, "");
_Static_assert(sizeof(struct ZeroBFI) == 4, "");
_Static_assert(sizeof(struct ZeroBFLL) == 4, "");
_Static_assert(sizeof(struct ZeroBFPlusFam) == 4, "");
#endif

#ifdef MSVC_1952_PLUS
_Static_assert(sizeof(struct SC) == 1, "");
_Static_assert(sizeof(struct SI) == 4, "");
_Static_assert(sizeof(struct SD) == 8, "");
_Static_assert(sizeof(struct SA) == 16, "");
_Static_assert(sizeof(struct SB) == 4, "");
_Static_assert(sizeof(struct ZeroArrC) == 1, "");
_Static_assert(sizeof(struct ZeroArrI) == 4, "");
_Static_assert(sizeof(struct ZeroBFC) == 4, "");
_Static_assert(sizeof(struct ZeroBFI) == 4, "");
_Static_assert(sizeof(struct ZeroBFLL) == 4, "");
_Static_assert(sizeof(struct ZeroBFPlusFam) == 1, "");
#endif
