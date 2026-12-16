// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -verify -emit-llvm -o - %s | FileCheck %s

// WDK KMDF pattern: #pragma section(".data") is implicitly read/write, so a
// const-qualified global allocated into ".data" must NOT be emitted as LLVM
// 'constant' (which would split .data into read-only and read-write sections).
#pragma section(".data")
__declspec(allocate(".data")) __declspec(selectany) extern const int kmdf_ctx_info = 42;
// CHECK: @kmdf_ctx_info = weak_odr dso_local global i32 42, section ".data", comdat, align 4

// Extended COFF section flags from #pragma section(...).
#pragma section(".s_shr", read, write, shared)
__declspec(allocate(".s_shr")) int g_shared = 1;
// CHECK: @g_shared = dso_local global i32 1, section ".s_shr", align 4 #[[SHR:[0-9]+]]

#pragma section(".s_nopg", read, write, nopage)
__declspec(allocate(".s_nopg")) int g_nopage = 2;
// CHECK: @g_nopage = dso_local global i32 2, section ".s_nopg", align 4 #[[NOPG:[0-9]+]]

#pragma section(".s_nocac", read, write, nocache)
__declspec(allocate(".s_nocac")) int g_nocache = 3;
// CHECK: @g_nocache = dso_local global i32 3, section ".s_nocac", align 4 #[[NOCAC:[0-9]+]]

#pragma section(".s_disc", read, execute, discard)
__declspec(allocate(".s_disc")) int g_disc = 4;
// CHECK: @g_disc = dso_local constant i32 4, section ".s_disc", align 4 #[[DISC:[0-9]+]]

#pragma section(".s_rwe", read, write, execute) // expected-warning {{attribute 'write' for '#pragma section' ignored when 'execute' is specified}}
__declspec(allocate(".s_rwe")) int g_rwe = 5;
// CHECK: @g_rwe = dso_local constant i32 5, section ".s_rwe", align 4 #[[RWE:[0-9]+]]

// C tentative definitions under #pragma bss_seg must retain their section even
// after #pragma bss_seg() pops, and carry IMAGE_SCN_CNT_UNINITIALIZED_DATA (128).
#pragma bss_seg("MYBSS")
int bss_tentative;
static int bss_static;
#pragma bss_seg()
int *use_bss_static(void) { return &bss_static; }
// CHECK-DAG: @bss_tentative = dso_local global i32 0, section "MYBSS", align 4 #[[BSS:[0-9]+]]
// CHECK-DAG: @bss_static = internal global i32 0, section "MYBSS", align 4 #[[BSS]]

// A C tentative definition under #pragma bss_seg followed by an initialized
// redeclaration must not self-conflict; it moves to the active data_seg (or
// default .data).
#pragma bss_seg(push, "MYBSS")
int bss_tent_then_init;
int bss_tent_then_dataseg;
int bss_tent_then_zero;
#pragma bss_seg(pop)
int bss_tent_then_init = 42;
#pragma data_seg(push, "MYDATA")
int bss_tent_then_dataseg = 7;
#pragma data_seg(pop)
int bss_tent_then_zero = 0;
// CHECK-DAG: @bss_tent_then_init = dso_local global i32 42, align 4{{$}}
// CHECK-DAG: @bss_tent_then_dataseg = dso_local global i32 7, section "MYDATA", align 4
// CHECK-DAG: @bss_tent_then_zero = dso_local global i32 0, align 4{{$}}

// Explicit __declspec(allocate(...)) on a tentative definition is preserved
// when a subsequent redeclaration initializes it.
#pragma section("MYALLOC", read, write)
__declspec(allocate("MYALLOC")) int explicit_alloc_then_init;
int explicit_alloc_then_init = 99;
// CHECK-DAG: @explicit_alloc_then_init = dso_local global i32 99, section "MYALLOC", align 4

// A C tentative const definition under #pragma const_seg followed by
// #pragma const_seg() and an initialized definition drops the tentative
// section (defaulting to .rdata), or adopts a new active const_seg.
#pragma const_seg("MYCONST")
const int const_tent_only;
const int const_tent_then_default;
const int const_tent_then_newseg;
#pragma const_seg()
const int const_tent_then_default = 99;
#pragma const_seg("MYCONST2")
const int const_tent_then_newseg = 77;
#pragma const_seg()
// CHECK-DAG: @const_tent_only = dso_local constant i32 0, section "MYCONST", align 4
// CHECK-DAG: @const_tent_then_default = dso_local constant i32 99, align 4{{$}}
// CHECK-DAG: @const_tent_then_newseg = dso_local constant i32 77, section "MYCONST2", align 4

// IMAGE_SCN_MEM_SHARED = 0x10000000 = 268435456
// CHECK-DAG: attributes #[[SHR]] = { "coff-section-flags"="268435456" }
// IMAGE_SCN_MEM_NOT_PAGED = 0x08000000 = 134217728
// CHECK-DAG: attributes #[[NOPG]] = { "coff-section-flags"="134217728" }
// IMAGE_SCN_MEM_NOT_CACHED = 0x04000000 = 67108864
// CHECK-DAG: attributes #[[NOCAC]] = { "coff-section-flags"="67108864" }
// IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_DISCARDABLE = 0x22000000 = 570425344
// CHECK-DAG: attributes #[[DISC]] = { "coff-section-flags"="570425344" }
// IMAGE_SCN_MEM_EXECUTE = 0x20000000 = 536870912
// CHECK-DAG: attributes #[[RWE]] = { "coff-section-flags"="536870912" }
// IMAGE_SCN_CNT_UNINITIALIZED_DATA = 0x80 = 128
// CHECK-DAG: attributes #[[BSS]] = { "coff-section-flags"="128" }
