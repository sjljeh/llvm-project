// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fsyntax-only -verify %s

// Implicit target builtins must not be accepted with mismatched pointer types.
// expected-error@+2 {{conflicting types for '__builtin_ia32_rdtscp'}}
// expected-note@+1 {{'__builtin_ia32_rdtscp' is a builtin with type}}
unsigned long long __builtin_ia32_rdtscp(float *);

// Pointers in mismatched address spaces must not be merged.
void addr_space_same_pointee(int *); // expected-note {{previous declaration is here}}
void addr_space_same_pointee(int __attribute__((address_space(1))) *); // expected-error {{conflicting types for 'addr_space_same_pointee'}}

void addr_space_diff_pointee(int *); // expected-note {{previous declaration is here}}
void addr_space_diff_pointee(float __attribute__((address_space(1))) *); // expected-error {{conflicting types for 'addr_space_diff_pointee'}}

void same_addr_space(int __attribute__((address_space(1))) *); // expected-note {{previous declaration is here}}
void same_addr_space(float __attribute__((address_space(1))) *); // expected-warning {{parameter 1 of 'same_addr_space' has a different pointer type in a redeclaration; this is a Microsoft compatibility extension}}
