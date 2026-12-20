// RUN: %clang_cc1 -fsyntax-only -verify -fms-extensions -fms-compatibility -triple x86_64-pc-windows-msvc %s

// Implicit code_seg followed by explicit #pragma section with matching execute bit: valid.
__declspec(code_seg("INIT")) void init_fn(void);
#pragma section("INIT", read, execute, discard)
__declspec(code_seg("INIT")) void init_fn(void) {}

// Implicit code_seg definition followed by explicit #pragma section: valid.
__declspec(code_seg("INIT2")) void init2_fn(void) {}
#pragma section("INIT2", read, execute, discard)

// Implicit data_seg followed by explicit read-only discardable #pragma section: valid.
#pragma data_seg("RDATA_D")
int rdata_d_var = 1;
#pragma section("RDATA_D", read, discard)

// Explicit #pragma section(read, execute) followed by __declspec(allocate): valid (matches cl.exe).
#pragma section("EXEC_ALLOC", read, execute)
__declspec(allocate("EXEC_ALLOC")) int exec_alloc_var = 1;

// Explicit #pragma section(read, execute) followed by #pragma data_seg: error (matches cl.exe C2194).
#pragma section("EXEC_DATA", read, execute) // expected-note {{#pragma entered here}}
#pragma data_seg("EXEC_DATA") // expected-error {{this causes a section type conflict with a prior #pragma section}}

// Implicit data_seg followed by explicit #pragma section with execute: error (matches cl.exe C2195).
#pragma data_seg("DATA_EXEC") // expected-note {{#pragma entered here}}
int data_exec_var = 1; // expected-note {{declared here}}
#pragma section("DATA_EXEC", read, execute) // expected-error {{this causes a section type conflict with 'data_exec_var'}}

// Implicit code_seg followed by explicit non-execute #pragma section: error (matches cl.exe C2194).
__declspec(code_seg("CODE_DATA")) void code_data_fn(void) {} // expected-note {{declared here}}
#pragma section("CODE_DATA", read, write) // expected-error {{this causes a section type conflict with 'code_data_fn'}}

// Two explicit #pragma sections with differing flags: error (matches cl.exe C3415).
#pragma section("DUP_SEC", read, execute) // expected-note {{#pragma entered here}}
#pragma section("DUP_SEC", read, execute, discard) // expected-error {{this causes a section type conflict with a prior #pragma section}}
