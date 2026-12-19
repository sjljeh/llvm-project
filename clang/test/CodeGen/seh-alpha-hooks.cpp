// REQUIRES: alpha-registered-target
//
// RUN: %clangxx -target alpha-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions \
// RUN:   -Wno-jump-seh-finally -O2 -S -emit-llvm -o - %s | FileCheck %s --check-prefix=IR
// RUN: %clangxx -target alpha-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions \
// RUN:   -Wno-jump-seh-finally -fasync-exceptions -O2 -S -mllvm -verify-machineinstrs -o - %s | FileCheck %s --check-prefixes=ASM,A32
// RUN: %clangxx -target alpha64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions \
// RUN:   -Wno-jump-seh-finally -fasync-exceptions -O2 -S -mllvm -verify-machineinstrs -o - %s | FileCheck %s --check-prefixes=ASM,A64
// RUN: %clangxx -target alpha-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions \
// RUN:   -Wno-jump-seh-finally -fasync-exceptions -O2 -c -mllvm -verify-machineinstrs -o %t32.obj %s
// RUN: llvm-nm --undefined-only %t32.obj | FileCheck %s --check-prefix=NM --implicit-check-not=_local_unwind
// RUN: %clangxx -target alpha64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions \
// RUN:   -Wno-jump-seh-finally -fasync-exceptions -O2 -c -mllvm -verify-machineinstrs -o %t64.obj %s
// RUN: llvm-nm --undefined-only %t64.obj | FileCheck %s --check-prefix=NM --implicit-check-not=_local_unwind

extern "C" {
void may_fault(void);
void nounwind_helper(void) noexcept;
int _setjmpex(void *jb);
void use_buf(const void *p);
}

// 1. __finally bailout uses 3-arg local-unwind filter on Alpha and lowers to
//    __jump_unwind(ParentCFA, TargetPc), not _local_unwind.
// IR-LABEL: define dso_local noundef signext i32 @"?seh_finally_bailout@@YAHPCH@Z"(
// IR:         invoke void @llvm.seh.localunwind()
// IR-LABEL: define linkonce_odr dso_local noundef signext i32 @__clang_seh_local_unwind_filter(
// IR-SAME:    ptr noundef {{.*}}, ptr noundef {{.*}}, ptr noundef {{.*}})
//
// ASM-LABEL: "?seh_finally_bailout@@YAHP{{E?}}CH@Z":
// ASM:         .seh_handler __C_specific_handler, @unwind, @except
// ASM-LABEL: "?dtor${{[0-9]+}}@?0??seh_finally_bailout@@YAHP{{E?}}CH@Z@4HA":
// A32:         ldah ${{[0-9]+}},.Ltmp{{[0-9]+}}($31)
// A64:         lda ${{[0-9]+}},.Ltmp{{[0-9]+}}($31) !refq3
// ASM:         bsr $26,$__jump_unwind..ng
int seh_finally_bailout(volatile int *p) {
  __try {
    may_fault();
  } __finally {
    if (*p)
      return 42;
  }
  return 0;
}

// 2. _setjmpex inside a catch funclet receives the funclet's own establisher
//    frame ($30 + FuncletSize), not parent's $15.
// ASM-LABEL: "?catch${{[0-9]+}}@?0??setjmpex_in_catch@@YAHP{{E?}}AX@Z@4HA":
// ASM:         lda $30,-[[CATCH_FS:[0-9]+]]($30)
// ASM:         trapb
// ASM-NEXT:    .seh_endprologue
// ASM:         lda $17,[[CATCH_FS]]($30)
// ASM:         bsr $26,$_setjmpex..ng
int setjmpex_in_catch(void *jb) {
  try {
    may_fault();
  } catch (int) {
    return _setjmpex(jb);
  }
  return 0;
}

// 3. Overaligned catch-by-value (> 16-byte Alpha stack alignment) catches by
//    reference (Adjectives = 11) and copies into a 32-byte aligned local.
struct alignas(32) Overaligned {
  int data[8];
  Overaligned(const Overaligned &o) {
    for (int i = 0; i < 8; ++i)
      data[i] = o.data[i];
  }
  ~Overaligned() {}
};

// IR-LABEL: define dso_local void @"?catch_overaligned@@YAXXZ"()
// IR:         catchpad within %{{.*}} [ptr @"??_R0?AUOveraligned@@@8", i32 11, ptr %{{.*}}]
//
// ASM-LABEL: "?catch_overaligned@@YAXXZ":
// ASM:         .long 11 # Adjectives
void catch_overaligned() {
  try {
    may_fault();
  } catch (Overaligned o) {
    use_buf(&o);
  }
}

// 4. Async-EH (/EHa) preserves EHContext state across nounwind calls inside try.
// ASM-LABEL: "?async_eh_nounwind@@YAHP{{E?}}CH@Z":
// ASM:         .seh_handler _CxxFrameHandler, @unwind, @except
// ASM:         trapb
// ASM-NEXT:    .seh_endprologue
// ASM:         stl $31,0([[EHC:\$[0-9]+]])
// ASM:         bsr $26,$nounwind_helper..ng
// ASM-NEXT:    ldl $0,0(
// ASM:         stl ${{[0-9]+}},0([[EHC]])
int async_eh_nounwind(volatile int *p) {
  try {
    nounwind_helper();
    return *p;
  } catch (...) {
    return -1;
  }
}

// NM-DAG: U _CxxFrameHandler
// NM-DAG: U __C_specific_handler
// NM-DAG: U __CxxEHGoto
// NM-DAG: U __jump_unwind
