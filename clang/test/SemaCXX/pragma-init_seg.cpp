// RUN: %clang_cc1 -fsyntax-only -verify -fms-extensions %s -triple x86_64-pc-win32
// RUN: %clang_cc1 -fsyntax-only -verify -fms-extensions %s -triple i686-pc-win32
// RUN: %clang_cc1 -fsyntax-only -verify -fms-extensions -std=c++98 %s -triple x86_64-pc-win32
// RUN: %clang_cc1 -fsyntax-only -verify -fms-extensions -std=c++11 %s -triple x86_64-pc-win32
// RUN: %clang_cc1 -fsyntax-only -verify -fms-extensions %s -triple i386-apple-darwin13.3.0
// RUN: %clang_cc1 -fsyntax-only -verify -fms-extensions -std=c++98 %s -triple i386-apple-darwin13.3.0
// RUN: %clang_cc1 -fsyntax-only -verify -fms-extensions -std=c++11 %s -triple i386-apple-darwin13.3.0

#ifndef __APPLE__
#pragma init_seg(L".my_seg") // expected-warning {{expected 'compiler', 'lib', 'user', or a string literal}}
#pragma init_seg( // expected-warning {{expected 'compiler', 'lib', 'user', or a string literal}}
#pragma init_seg asdf // expected-warning {{missing '('}}
#pragma init_seg) // expected-warning {{missing '('}}
#pragma init_seg("a" "b") // no warning
#pragma init_seg("a", "b") // expected-warning {{expected identifier in '#pragma init_seg'}}
#pragma init_seg("a") asdf // expected-warning {{extra tokens at end of '#pragma init_seg'}}
#pragma init_seg("\x") // expected-error {{\x used with no following hex digits}}
#pragma init_seg("a" L"b") // expected-warning {{expected non-wide string literal in '#pragma init_seg'}}

#pragma init_seg(compiler)

int __cdecl myexit(void (__cdecl *pf)(void));
#pragma init_seg(".myseg", myexit)
#pragma init_seg(".CRT$XCU", myexit)

#if __cplusplus >= 201103L
int __cdecl myexit_noexcept(void (__cdecl *pf)(void)) noexcept;
#pragma init_seg(".myseg_ne", myexit_noexcept)
#endif

int bad_func(int x);
#pragma init_seg(".myseg2", bad_func) // expected-error {{'#pragma init_seg' function 'bad_func' must have type 'int (*)(void (__cdecl *)(void))'}}

long __cdecl bad_ret_long(void (__cdecl *pf)(void));
#pragma init_seg(".myseg_long", bad_ret_long) // expected-error {{'#pragma init_seg' function 'bad_ret_long' must have type 'int (*)(void (__cdecl *)(void))'}}

unsigned int __cdecl bad_ret_uint(void (__cdecl *pf)(void));
#pragma init_seg(".myseg_uint", bad_ret_uint) // expected-error {{'#pragma init_seg' function 'bad_ret_uint' must have type 'int (*)(void (__cdecl *)(void))'}}

int __cdecl bad_cb_ret(int (__cdecl *pf)(void));
#pragma init_seg(".myseg_cbret", bad_cb_ret) // expected-error {{'#pragma init_seg' function 'bad_cb_ret' must have type 'int (*)(void (__cdecl *)(void))'}}

int __cdecl bad_cb_arg(void (__cdecl *pf)(int));
#pragma init_seg(".myseg_cbarg", bad_cb_arg) // expected-error {{'#pragma init_seg' function 'bad_cb_arg' must have type 'int (*)(void (__cdecl *)(void))'}}

int __cdecl bad_vararg(void (__cdecl *pf)(void), ...);
#pragma init_seg(".myseg_va", bad_vararg) // expected-error {{'#pragma init_seg' function 'bad_vararg' must have type 'int (*)(void (__cdecl *)(void))'}}

#ifdef _M_IX86
int __stdcall bad_stdcall(void (__cdecl *pf)(void));
#pragma init_seg(".myseg_sc", bad_stdcall) // expected-error {{'#pragma init_seg' function 'bad_stdcall' must have type 'int (*)(void (__cdecl *)(void))'}}

int __fastcall bad_fastcall(void (__cdecl *pf)(void));
#pragma init_seg(".myseg_fc", bad_fastcall) // expected-error {{'#pragma init_seg' function 'bad_fastcall' must have type 'int (*)(void (__cdecl *)(void))'}}

int __cdecl bad_cb_stdcall(void (__stdcall *pf)(void));
#pragma init_seg(".myseg_cbsc", bad_cb_stdcall) // expected-error {{'#pragma init_seg' function 'bad_cb_stdcall' must have type 'int (*)(void (__cdecl *)(void))'}}
#endif

#pragma init_seg(".myseg3", no_such_func) // expected-error {{use of undeclared identifier 'no_such_func'}}

#else
#pragma init_seg(compiler) // expected-warning {{'#pragma init_seg' is only supported when targeting a Microsoft environment}}
#endif

int f();
int __declspec(thread) x = f(); // expected-error {{initializer for thread-local variable must be a constant expression}}
#if __cplusplus >= 201103L
// expected-note@-2 {{use 'thread_local' to allow this}}
#endif
