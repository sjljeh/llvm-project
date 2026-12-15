// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility -verify %s

unsigned _rotl(unsigned, int);
unsigned long long __rdtsc(void);

#pragma function(__rdtsc, _rotl)
unsigned long long __rdtsc(void) { return 0; }
unsigned _rotl(unsigned value, int shift) { return value; }

void __debugbreak(void) {} // expected-error {{definition of builtin function '__debugbreak'}}
