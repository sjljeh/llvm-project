// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s

// In a `noexcept` SEH function (__C_specific_handler_noexcept),
// EHScopeStack::pushCleanup must NOT elide DestroyActiveSEHFinallyReturnValue's
// EH cleanup, because SEH hardware faults inside __finally still unwind out of
// `*_noexcept` frames and must destroy an active NonTrivial return object.

struct NonTrivial {
  int id;
  NonTrivial(int i) noexcept;
  NonTrivial(const NonTrivial &o) noexcept;
  ~NonTrivial() noexcept;
};

NonTrivial noexcept_seh_finally_fault() noexcept {
  __try {
    return NonTrivial(1);
  } __finally {
    *(volatile int *)0 = 0;
  }
}

// CHECK-LABEL: define dso_local void @"?noexcept_seh_finally_fault@@YA?AUNonTrivial@@XZ"
// CHECK: personality ptr @__C_specific_handler_noexcept
// CHECK: invoke void @"?fin$0@0@noexcept_seh_finally_fault@@"
// CHECK: cleanuppad within none []
// CHECK: call void @"??1NonTrivial@@QEAA@XZ"
