// RUN: %clang_cc1 -fms-compatibility -fms-extensions -std=c++14 -triple i686-pc-windows-msvc -E %s | FileCheck %s --check-prefix=PP
// RUN: %clang_cc1 -fms-compatibility -fms-extensions -std=c++14 -triple i686-pc-windows-msvc -emit-llvm -o - %s | FileCheck %s --check-prefix=IR
// RUN: %clang_cl --target=i686-pc-windows-msvc /std:c++14 /Zc:preprocessor /Zs %s -Xclang -verify=CONFORMING
// RUN: %clang_cc1 -fms-compatibility -fms-extensions -std=c++17 -triple x86_64-pc-windows-msvc -DPCH_HEADER -emit-pch -o %t.udl.pch -x c++-header %s
// RUN: %clang_cc1 -fms-compatibility -fms-extensions -std=c++17 -triple x86_64-pc-windows-msvc -DPCH_USE -include-pch %t.udl.pch -fsyntax-only -verify=pch %s

#if defined(PCH_USE)
// pch-no-diagnostics
#define M_PCH1 "a:"_Alignas
#define M_PCH2 "b:"_Generic
const char *pch_s1 = M_PCH1;
const char *pch_s2 = M_PCH2;
#elif defined(PCH_HEADER)
#define _Alignas "ok1"
#define _Generic "ok2"
#else

// In MSVC traditional preprocessor mode, string and character literals inside
// macro replacement lists (and macro arguments) expand ud-suffix identifiers
// that name macro parameters or active macros, while preserving real C++11
// user-defined literals and leaving non-macro literals and numeric literals
// unchanged.

struct Tag { int v; };
Tag operator""_real(const char *, decltype(sizeof(0))) { return {1}; }
Tag operator""_nocall(const char *, decltype(sizeof(0))) { return {2}; }
Tag operator""_rec(const char *, decltype(sizeof(0))) { return {3}; }
Tag operator""_num(unsigned long long) { return {4}; }

#define __SYMBOL(N) "_" #N
#define __IMPORTSYMBOL(N) "__imp__" #N
#define __CREATE_ALIAS(N) \
  __pragma(comment(linker, "/alternatename:"__SYMBOL(N) "=" __IMPORTSYMBOL(N)))

// CONFORMING-error@+2 {{string literal with user-defined suffix cannot be used here}}
// CONFORMING-error@+1 {{pragma comment requires parenthesized identifier and optional string}}
__CREATE_ALIAS(NlsMbCodePageTag)
// IR: !{!"/alternatename:_NlsMbCodePageTag=__imp__NlsMbCodePageTag"}

#define M_LATE "p:"_LATE_OBJ
#define _LATE_OBJ "ok"
#define M_WIDE L"p:"_LATE_OBJ
#define M_RAW R"(p:)"_LATE_OBJ
#define M_PARAM(_p) "p:"_p
#define M_REAL "hi"_real
#define _nocall(x) "_" #x
#define M_NOCALL "p:"_nocall
#define _rec "p:"_rec
#define _num +1
#define M_NUM 123_num
#define ID(x) x
#define _LATE_FN(y) "fn:" #y
#define STR(x) #x
#define CALL_STR(x) STR(x)
#define _CHAR_SUF + 1
#define M_CHAR 'a'_CHAR_SUF
#define M_CHAR_P(_p) 'a'_p

// PP: const char *s1 = "p:""ok";
const char *s1 = M_LATE; // CONFORMING-error {{no matching literal operator for call to 'operator""_LATE_OBJ'}}
// PP: const wchar_t *s2 = L"p:""ok";
const wchar_t *s2 = M_WIDE; // CONFORMING-error {{no matching literal operator for call to 'operator""_LATE_OBJ'}}
// PP: const char *s3 = R"(p:)""ok";
const char *s3 = M_RAW; // CONFORMING-error {{no matching literal operator for call to 'operator""_LATE_OBJ'}}
// PP: const char *s4 = "p:""arg";
const char *s4 = M_PARAM("arg"); // CONFORMING-error {{no matching literal operator for call to 'operator""_p'}}
// PP: Tag t1 = "hi"_real;
Tag t1 = M_REAL;
// PP: Tag t2 = "p:"_nocall;
Tag t2 = M_NOCALL;
// PP: Tag t3 = "p:"_rec;
Tag t3 = _rec;
// PP: Tag t3b = "p:"_rec;
Tag t3b = ID(_rec);
// PP: Tag t3c = "p:"_rec;
Tag t3c = ID(ID(_rec));
// PP: Tag t4 = 123_num;
Tag t4 = M_NUM;
// PP: const char *s5 = "p:""ok";
const char *s5 = ID("p:"_LATE_OBJ); // CONFORMING-error {{no matching literal operator for call to 'operator""_LATE_OBJ'}}
// PP: const char *s6 = "\"p:\"\"ok\"";
const char *s6 = CALL_STR("p:"_LATE_OBJ);
// PP: const char *s7 = "\"p:\"\"fn:\" \"123\"";
const char *s7 = CALL_STR("p:"_LATE_FN(123));
// PP: int c1 = 'a'+ 1;
int c1 = M_CHAR; // CONFORMING-error {{no matching literal operator for call to 'operator""_CHAR_SUF'}}
// PP: int c2 = 'a'+ 2;
int c2 = M_CHAR_P(+ 2); // CONFORMING-error {{no matching literal operator for call to 'operator""_p'}}
#endif
