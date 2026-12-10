// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -target-feature +taso -fms-extensions -fsyntax-only -verify=win32 %s
// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -fms-extensions -fsyntax-only -verify=win64 %s
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -xtaso_short -fsyntax-only -verify=elfshort %s
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -xtaso -fsyntax-only -verify=elftaso %s

#if defined(_WIN32) && !defined(_WIN64)
// Alpha32 TASO (ILP32 default, explicit __ptr64 is 8 bytes)
// win32-no-diagnostics
_Static_assert(sizeof(void *) == 4, "Alpha32 default pointer must be 4 bytes");
_Static_assert(sizeof(void *__ptr32) == 4, "Alpha32 __ptr32 must be 4 bytes");
_Static_assert(sizeof(void *__ptr64) == 8, "Alpha32 __ptr64 must be 8 bytes");
_Static_assert(_Alignof(void *__ptr64) == 8, "Alpha32 __ptr64 align must be 8");

#pragma pointer_size save
#pragma pointer_size 64
_Static_assert(sizeof(int *) == 8, "#pragma pointer_size 64 on Alpha32");
_Static_assert(sizeof(int *__ptr32) == 4, "explicit __ptr32 overrides pragma");
#pragma pointer_size short
_Static_assert(sizeof(int *) == 4, "#pragma pointer_size short");
#pragma pointer_size restore
_Static_assert(sizeof(int *) == 4, "#pragma pointer_size restore");

#elif defined(_WIN64)
// Alpha64 (LLP64 default, explicit __ptr32 is 4 bytes)
// win64-no-diagnostics
_Static_assert(sizeof(void *) == 8, "Alpha64 default pointer must be 8 bytes");
_Static_assert(sizeof(void *__ptr32) == 4, "Alpha64 __ptr32 must be 4 bytes");
_Static_assert(_Alignof(void *__ptr32) == 4, "Alpha64 __ptr32 align must be 4");
_Static_assert(sizeof(void *__ptr64) == 8, "Alpha64 __ptr64 must be 8 bytes");

#pragma pointer_size save
#pragma pointer_size 32
_Static_assert(sizeof(int *) == 4, "#pragma pointer_size 32 on Alpha64");
_Static_assert(sizeof(int *__ptr64) == 8, "explicit __ptr64 overrides pragma");
#pragma required_pointer_size long
_Static_assert(sizeof(int *) == 8, "#pragma required_pointer_size long");
#pragma required_pointer_size 32
_Static_assert(sizeof(int *) == 4, "#pragma required_pointer_size 32");
#pragma pointer_size restore
_Static_assert(sizeof(int *) == 8, "#pragma pointer_size restore");

#elif defined(__INITIAL_POINTER_SIZE) && __INITIAL_POINTER_SIZE == 32
// Alpha ELF -xtaso_short: LP64 long (8 bytes) with 32-bit default pointers.
_Static_assert(sizeof(long) == 8, "-xtaso_short keeps 64-bit long");
_Static_assert(sizeof(void *) == 4, "-xtaso_short defaults to 32-bit pointers");

#pragma pointer_size save
#pragma pointer_size 64
_Static_assert(sizeof(void *) == 8, "#pragma pointer_size 64 under -xtaso_short");
#pragma pointer_size restore
_Static_assert(sizeof(void *) == 4, "restore back to 32-bit pointers");

#pragma pointer_size restore // elfshort-warning {{'#pragma pointer_size restore' failed: pointer_size stack is empty}}
#pragma pointer_size bogus   // elfshort-warning {{incorrect use of '#pragma pointer_size (32|64|short|long|save|restore)' - ignored}}

#else
// Alpha ELF -xtaso: LP64 default (64-bit pointers) with #pragma pointer_size enabled.
// elftaso-no-diagnostics
_Static_assert(__INITIAL_POINTER_SIZE == 64, "-xtaso sets __INITIAL_POINTER_SIZE to 64");
_Static_assert(sizeof(long) == 8, "-xtaso keeps 64-bit long");
_Static_assert(sizeof(void *) == 8, "-xtaso defaults to 64-bit pointers");

#pragma pointer_size __save
#pragma pointer_size __short
_Static_assert(sizeof(void *) == 4, "#pragma pointer_size __short");
#pragma pointer_size __long
_Static_assert(sizeof(void *) == 8, "#pragma pointer_size __long");
#pragma pointer_size __restore
_Static_assert(sizeof(void *) == 8, "#pragma pointer_size __restore");
#endif
