// REQUIRES: mips-registered-target
//
// RUN: %clangxx -target mipsel-pc-windows-msvc12.0 -fms-extensions -fexceptions -fcxx-exceptions \
// RUN:   -Wno-jump-seh-finally -O2 -S -emit-llvm -o - %s | FileCheck %s --check-prefix=IR
// RUN: %clangxx -target mipsel-pc-windows-msvc12.0 -fms-extensions -fexceptions -fcxx-exceptions \
// RUN:   -Wno-jump-seh-finally -O2 -S -mllvm -verify-machineinstrs -o - %s | FileCheck %s --check-prefix=ASM
// RUN: %clangxx -target mipsel-pc-windows-msvc12.0 -fms-extensions -fexceptions -fcxx-exceptions \
// RUN:   -Wno-jump-seh-finally -fasync-exceptions -O2 -c -mllvm -verify-machineinstrs -o %t.obj %s
// RUN: llvm-nm --undefined-only %t.obj | FileCheck %s --check-prefix=NM --implicit-check-not=_local_unwind

// NM: U __jump_unwind

extern "C" {
void may_fault(void);
int _setjmpex(void *jb);
void use_buf(const void *p);
}

// 1. Returning out of __finally during unwind emits a 3-arg local-unwind filter
//    on MIPS and lowers to __jump_unwind($fp, target) inside the funclet.
// IR-LABEL: define dso_local noundef i32 @"?seh_finally_bailout@@YAHPCH@Z"(
// IR:         invoke void @llvm.seh.localunwind()
// IR-LABEL: define linkonce_odr dso_local noundef i32 @__clang_seh_local_unwind_filter(
// IR-SAME:    ptr noundef {{.*}}, ptr noundef {{.*}}, ptr noundef {{.*}})
//
// ASM-LABEL: "?seh_finally_bailout@@YAHPCH@Z":
// ASM:         .seh_handler __C_specific_handler, @unwind, @except
// ASM-LABEL: "?dtor${{[0-9]+}}@?0??seh_finally_bailout@@YAHPCH@Z@4HA":
// ASM:         move $fp, $2
// ASM:         .seh_endprologue
// ASM:         jal __jump_unwind
// ASM-NEXT:    addiu $4, $fp, 0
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
//    frame ($sp + FuncletSize), not the parent's $fp.
// ASM-LABEL: "?catch${{[0-9]+}}@?0??setjmpex_in_catch@@YAHPAX@Z@4HA":
// ASM:         addiu $sp, $sp, -[[CATCH_FS:[0-9]+]]
// ASM:         move $fp, $2
// ASM:         .seh_endprologue
// ASM:         jal _setjmpex
// ASM-NEXT:    addiu $5, $sp, [[CATCH_FS]]
int setjmpex_in_catch(void *jb) {
  try {
    may_fault();
  } catch (int) {
    return _setjmpex(jb);
  }
  return 0;
}

// 3. Overaligned catch-by-value (> 8-byte MIPS32 stack alignment) catches by
//    reference (Adjectives = 11: IsConst|IsVolatile|IsReference) and copies
//    into a 32-byte aligned local slot without failing fixed-object layout.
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
