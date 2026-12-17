// RUN: %clang_cc1 -triple powerpcle-pc-windows-msvc -fms-extensions -DVALID -fsyntax-only -verify=valid %s
// RUN: %clang_cc1 -triple powerpcle-pc-windows-msvc -fms-extensions -DBAD_RET -fsyntax-only -verify=ppc %s
// RUN: %clang_cc1 -triple powerpcle-pc-windows-msvc -fms-extensions -DBAD_PARAM -fsyntax-only -verify=ppc %s
// RUN: %clang_cc1 -triple powerpcle-pc-windows-msvc -fms-extensions -DBAD_BOTH -fsyntax-only -verify=ppc %s
// RUN: %clang_cc1 -triple powerpcle-pc-windows-msvc -fms-extensions -std=c23 -DBAD_VARIADIC -fsyntax-only -verify=ppc %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -DX86_PTR -fsyntax-only -verify=x86 %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -DX86_INT -fsyntax-only -verify=x86 %s

#ifdef VALID
// valid-no-diagnostics
struct TEB;
struct TEB *__builtin_get_gpr13(void);
#endif

#ifdef BAD_RET
// ppc-error@+2 {{conflicting types for '__builtin_get_gpr13'}}
// ppc-note@+1 {{'__builtin_get_gpr13' is a builtin with type}}
int __builtin_get_gpr13(void);
#endif

#ifdef BAD_PARAM
// ppc-error@+2 {{conflicting types for '__builtin_get_gpr13'}}
// ppc-note@+1 {{'__builtin_get_gpr13' is a builtin with type}}
void *__builtin_get_gpr13(int);
#endif

#ifdef BAD_BOTH
// ppc-error@+2 {{conflicting types for '__builtin_get_gpr13'}}
// ppc-note@+1 {{'__builtin_get_gpr13' is a builtin with type}}
int __builtin_get_gpr13(int);
#endif

#ifdef BAD_VARIADIC
// ppc-error@+2 {{conflicting types for '__builtin_get_gpr13'}}
// ppc-note@+1 {{'__builtin_get_gpr13' is a builtin with type}}
void *__builtin_get_gpr13(...);
#endif

#ifdef X86_PTR
// X86::BI__builtin_ia32_rdtsc shares BuiltinID (FirstTSBuiltin + 1) with
// PPC::BI__builtin_get_gpr13; verify the PPC Windows rule never matches x86.
// x86-error@+2 {{conflicting types for '__builtin_ia32_rdtsc'}}
// x86-note@+1 {{'__builtin_ia32_rdtsc' is a builtin with type}}
void *__builtin_ia32_rdtsc(void);
#endif

#ifdef X86_INT
// x86-error@+2 {{conflicting types for '__builtin_ia32_rdtsc'}}
// x86-note@+1 {{'__builtin_ia32_rdtsc' is a builtin with type}}
int __builtin_ia32_rdtsc(int);
#endif
