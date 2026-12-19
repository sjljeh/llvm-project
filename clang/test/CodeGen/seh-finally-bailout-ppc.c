// REQUIRES: powerpc-registered-target
//
// RUN: %clang -target powerpcle-pc-windows-msvc12.0 -fms-extensions -fexceptions \
// RUN:   -Wno-jump-seh-finally -O0 -S -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=IR
// RUN: %clang -target powerpcle-pc-windows-msvc12.0 -fms-extensions -fexceptions \
// RUN:   -Wno-jump-seh-finally -O0 -S -o - %s \
// RUN:   | FileCheck %s --check-prefix=ASM
// RUN: %clang -target powerpcle-pc-windows-msvc12.0 -fms-extensions -fexceptions \
// RUN:   -Wno-jump-seh-finally -O0 -c -o %t.obj %s
// RUN: llvm-nm --undefined-only %t.obj \
// RUN:   | FileCheck %s --check-prefix=NM

extern void may_fault(void);

int seh_finally_return(volatile int *p) {
  __try {
    may_fault();
  } __finally {
    if (*p)
      return 42;
  }
  return 0;
}

// Jumps out of a finally during unwind use the NT PowerPC CRT's __jump_unwind
// helper, passing the parent function's establisher frame (incoming SP) in r3.
// IR-LABEL: define dso_local i32 @seh_finally_return(
// IR: invoke void @llvm.seh.localunwind()
// IR: catchpad within {{.*}} [ptr @__clang_seh_local_unwind_filter]
// IR: define linkonce_odr dso_local i32 @__clang_seh_local_unwind_filter(
// IR: declare void @llvm.seh.localunwind()

// ASM-LABEL: ..seh_finally_return:
// ASM: .seh_handler __C_specific_handler, @unwind, @except
// ASM: stwu 1, -[[PARENT_FS:[0-9]+]](1)
// ASM: addi 3, 31, [[PARENT_FS]]
// ASM: bl ..__jump_unwind

// NM-NOT: _local_unwind
// NM: U ..__jump_unwind
// NM: U __C_specific_handler
