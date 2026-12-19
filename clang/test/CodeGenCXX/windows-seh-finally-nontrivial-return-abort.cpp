// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s

// Aborted non-trivial return inside an outer __finally:
// (1) Must NOT prematurely destroy the outer __try's active return object
//     (Tracked(1)) before the inner __finally finishes without aborting.
// (2) When the inner __finally aborts the return via `goto done`, it must
//     destroy the aborted Tracked(42) and NOT leave seh.finally.retval.active
//     set to true when exiting the outer __finally normally (which otherwise
//     leaks Tracked(42) if a subsequent call throws).

struct Tracked {
  int id;
  Tracked(int i) noexcept;
  Tracked(const Tracked &o) noexcept;
  ~Tracked() noexcept;
};

void do_throw();

Tracked aborted_inner_return_preserves_outer() {
  __try {
    return Tracked(1);
  } __finally {
    __try {
      return Tracked(2);
    } __finally {
      goto done;
    }
  done:;
  }
}

Tracked aborted_inner_return_no_leak() {
  volatile int x = 0;
  __try {
    x = 1;
  } __finally {
    __try {
      return Tracked(42);
    } __finally {
      goto done;
    }
  done:
    x = 2;
  }
  do_throw();
  return Tracked(99);
}

// In aborted_inner_return_preserves_outer's outer __finally (?fin$0):
// Because `return Tracked(2)` is inside a nested __try whose __finally can
// abort via `goto done`, it must NOT directly destroy the host's agg.result
// (Tracked(1)) inside the inner __try before exiting ?fin$0! Instead, the
// inner return must be staged (or Tracked(2) destroyed on the `goto done`
// abort path) without clobbering agg.result before ?fin$0 commits its bailout.
// CHECK-LABEL: define internal void @"?fin$0@0@aborted_inner_return_preserves_outer@@"
// CHECK: %seh.finally.retval.tmp = alloca %struct.Tracked

// In aborted_inner_return_no_leak's outer __finally (?fin$0):
// The `goto done` bailout aborting `return Tracked(42)` must destroy the
// staged Tracked(42) (and NOT leave host's seh.finally.retval.active = true
// on normal completion of ?fin$0).
// CHECK-LABEL: define internal void @"?fin$0@0@aborted_inner_return_no_leak@@"
// CHECK: %seh.finally.retval.tmp = alloca %struct.Tracked
// CHECK: call{{.*}}@"??1Tracked@@
