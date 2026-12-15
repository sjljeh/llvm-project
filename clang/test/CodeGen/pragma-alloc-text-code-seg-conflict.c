// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -verify -emit-llvm -o - %s | FileCheck %s

// #pragma alloc_text must not be silently overridden by a later #pragma code_seg.
int init_fn(int x);
#pragma alloc_text("INIT", init_fn) // expected-note {{#pragma entered here}}
#pragma code_seg("PAGE")
int init_fn(int x) { return x + 1; } // expected-warning {{'#pragma code_seg' section 'PAGE' ignored for 'init_fn'; already placed in section 'INIT' by '#pragma alloc_text'}}
#pragma code_seg()
// CHECK: define dso_local i32 @init_fn(i32 noundef %x) #{{[0-9]+}} section "INIT"

// Explicit __declspec(code_seg(...)) overrides both #pragma alloc_text and
// #pragma code_seg without emitting a misleading alloc_text-vs-code_seg warning.
int explicit_fn(int x);
#pragma alloc_text("INIT", explicit_fn)
#pragma code_seg("PAGE")
__declspec(code_seg("EXPLICIT")) int explicit_fn(int x) { return x + 2; }
#pragma code_seg()
// CHECK: define dso_local i32 @explicit_fn(i32 noundef %x) #{{[0-9]+}} section "EXPLICIT"
