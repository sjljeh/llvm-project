// Test serialization of Microsoft section and pragma stack state across PCH:
// #pragma section, #pragma code_seg/data_seg/bss_seg/const_seg (including push/pop
// with slot labels), #pragma alloc_text, #pragma strict_gs_check,
// #pragma vtordisp, and #pragma init_seg.

// Without PCH:
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -stack-protector 1 -include %s -emit-llvm -o - %s | FileCheck %s

// With PCH:
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -stack-protector 1 -emit-pch -o %t.pch -x c++-header %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -stack-protector 1 -include-pch %t.pch -emit-llvm -o - %s | FileCheck %s

// Verify /Yc-style PCH+obj (decl inside PCH gets #pragma section COFF flags):
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -DYC_DECL -emit-pch -o %t.yc.pch -x c++-header %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -DYC_DECL -include-pch %t.yc.pch -emit-llvm -o - %s | FileCheck --check-prefix=YC %s

// Verify chained PCH popping pragmas back to default does not leak PCH1 state:
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -stack-protector 1 -DCHAIN1 -emit-pch -o %t.c1.pch -x c++-header %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -stack-protector 1 -DCHAIN2 -include-pch %t.c1.pch -emit-pch -o %t.c2.pch -x c++-header %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -stack-protector 1 -DCHAIN_TU -include-pch %t.c2.pch -emit-llvm -o - %s | FileCheck --check-prefix=CHAIN %s

#if defined(CHAIN_TU)
extern "C" void chain_normal_fn() {}
struct ChainDerived : virtual ChainBase { ChainDerived() {} void f() override {} int b; };
static_assert(sizeof(ChainDerived) == 40, "vtordisp(0) leaked across chained PCH");
extern "C" void chain_esc(int **p);
extern "C" int chain_gs_fn(int *p) { int *lp = p; chain_esc(&lp); return *lp; }
// CHAIN: define dso_local void @chain_normal_fn() #[[CHAIN_ATTR:[0-9]+]] {
// CHAIN-NOT: section "MYCODE"
// CHAIN: define dso_local i32 @chain_gs_fn(ptr noundef %p) #[[CHAIN_ATTR]] {
// CHAIN: attributes #[[CHAIN_ATTR]] = {{{.*}} ssp {{.*}}}
// CHAIN-NOT: sspstrong
#elif defined(CHAIN2)
#pragma code_seg(pop)
#pragma vtordisp(pop)
#pragma strict_gs_check(pop)
#elif defined(CHAIN1)
#pragma code_seg(push, "MYCODE")
#pragma vtordisp(push, 0)
#pragma strict_gs_check(push, off)
#pragma strict_gs_check(on)
struct ChainBase { virtual void f() {} int a; };
#elif !defined(HEADER)
#define HEADER

#pragma section("MYDISC", read, write, discard)
#pragma section("MYNOPG", read, write, nopage)
#pragma section("MYSHAR", read, write, shared)
#pragma section("MYNCAC", read, write, nocache)
#pragma section("MYROWR", read, write)

#ifdef YC_DECL
__declspec(allocate("MYDISC")) int g_in_pch_disc = 42;
#else

extern "C" int alloc_text_fn(void);
#pragma alloc_text("MYALLOC", alloc_text_fn)

#pragma code_seg(push, lbl_code, "MYCODE")
#pragma data_seg(push, lbl_data, "MYDATA")
#pragma bss_seg(push, lbl_bss, "MYBSS")
#pragma const_seg(push, lbl_const, "MYCONST")

#pragma strict_gs_check(push, off)
#pragma strict_gs_check(on)

struct Base {
  virtual void f() {}
  int b;
};
#pragma vtordisp(push, 0)

extern "C" int __cdecl my_init_exit(void (__cdecl *)(void));
#pragma init_seg(".MYINIT", my_init_exit)

#endif

#else // Consumer TU

#ifndef YC_DECL

extern "C" int get_init_val(void);
struct HasDtor { int v; ~HasDtor(); };
HasDtor g_dyn_init = { get_init_val() };

int g_in_mydata = 1;
int g_in_mybss;
extern const int g_in_myconst = 2;

int fn_in_mycode(void) { return g_in_mydata + g_in_mybss + g_in_myconst; }

// Pop named slots pushed in the PCH.
#pragma code_seg(pop, lbl_code)
#pragma data_seg(pop, lbl_data)
#pragma bss_seg(pop, lbl_bss)
#pragma const_seg(pop, lbl_const)
#pragma strict_gs_check(pop)

int fn_after_pop(void) { return 7; }
int g_after_pop = 8;

extern "C" int alloc_text_fn(void) { return 99; }

__declspec(allocate("MYDISC")) int g_disc = 3;
__declspec(allocate("MYNOPG")) int g_nopg = 4;
__declspec(allocate("MYSHAR")) int g_shar = 5;
__declspec(allocate("MYNCAC")) int g_ncac = 6;
__declspec(allocate("MYROWR")) extern const int g_rowr = 7;

// Under vtordisp(0), Derived has no vtordisp field before virtual Base.
struct DerivedNoVtor : virtual Base {
  DerivedNoVtor() {}
  void f() override {}
  int d;
};
#pragma vtordisp(pop)
struct DerivedWithVtor : virtual Base {
  DerivedWithVtor() {}
  void f() override {}
  int d;
};
static_assert(sizeof(DerivedNoVtor) < sizeof(DerivedWithVtor),
              "vtordisp pragma stack should persist across PCH");

#endif // !YC_DECL
#endif // HEADER

// CHECK-DAG: @"?g_in_mydata@@3HA" = dso_local global i32 1, section "MYDATA"
// CHECK-DAG: @"?g_in_mybss@@3HA" = dso_local global i32 0, section "MYBSS",{{.*}}#[[BSS_ATTR:[0-9]+]]
// CHECK-DAG: @"?g_in_myconst@@3HB" = dso_local constant i32 2, section "MYCONST"
// CHECK-DAG: @"?g_after_pop@@3HA" = dso_local global i32 8, align 4{{$}}
// CHECK-DAG: @"?g_disc@@3HA" = dso_local global i32 3, section "MYDISC",{{.*}}#[[DISC_ATTR:[0-9]+]]
// CHECK-DAG: @"?g_nopg@@3HA" = dso_local global i32 4, section "MYNOPG",{{.*}}#[[NOPG_ATTR:[0-9]+]]
// CHECK-DAG: @"?g_shar@@3HA" = dso_local global i32 5, section "MYSHAR",{{.*}}#[[SHAR_ATTR:[0-9]+]]
// CHECK-DAG: @"?g_ncac@@3HA" = dso_local global i32 6, section "MYNCAC",{{.*}}#[[NCAC_ATTR:[0-9]+]]
// CHECK-DAG: @"?g_rowr@@3HB" = dso_local global i32 7, section "MYROWR"
// CHECK-DAG: @"??__Eg_dyn_init@@YAXXZ"{{.*}}section ".MYINIT"
// CHECK-DAG: call i32 @my_init_exit(ptr @"??__Fg_dyn_init@@YAXXZ")
// CHECK-DAG: define dso_local noundef i32 @"?fn_in_mycode@@YAHXZ"() #[[GS_ON:[0-9]+]] section "MYCODE"
// CHECK-DAG: define dso_local noundef i32 @"?fn_after_pop@@YAHXZ"() #[[GS_OFF:[0-9]+]] {
// CHECK-DAG: define dso_local i32 @alloc_text_fn() #{{[0-9]+}} section "MYALLOC"
// CHECK-DAG: attributes #[[BSS_ATTR]] = { "coff-section-flags"="128" }
// CHECK-DAG: attributes #[[DISC_ATTR]] = { "coff-section-flags"="33554432" }
// CHECK-DAG: attributes #[[NOPG_ATTR]] = { "coff-section-flags"="134217728" }
// CHECK-DAG: attributes #[[SHAR_ATTR]] = { "coff-section-flags"="268435456" }
// CHECK-DAG: attributes #[[NCAC_ATTR]] = { "coff-section-flags"="67108864" }
// CHECK-DAG: attributes #[[GS_ON]] = {{{.*}}sspstrong{{.*}}}
// CHECK-DAG: attributes #[[GS_OFF]] = {{{.*}} ssp {{.*}}}

// YC: @"?g_in_pch_disc@@3HA" = dso_local global i32 42, section "MYDISC",{{.*}}#[[YC_DISC:[0-9]+]]
// YC: attributes #[[YC_DISC]] = { "coff-section-flags"="33554432" }
