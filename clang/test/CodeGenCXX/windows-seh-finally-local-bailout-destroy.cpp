// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s

// Inside an outlined __finally helper (?fin$0), a local
// non-return bailout (goto local_done) from an inner __finally (?fin$1) that
// aborts `return NonTrivial(1)` skips emitDestroyIfActiveSEHFinallyReturnValue
// because of `if (!CGF.IsOutlinedSEHHelper)`, leaking NonTrivial(1).

struct NonTrivial {
  int id;
  NonTrivial(int i) noexcept;
  NonTrivial(const NonTrivial &o) noexcept;
  ~NonTrivial() noexcept;
};

void might_throw();

NonTrivial local_bailout_in_finally(int cond) {
  __try {
    might_throw();
  } __finally {
    __try {
      return NonTrivial(1);
    } __finally {
      if (cond)
        goto local_done;
    }
  local_done:;
  }
  might_throw();
  return NonTrivial(2);
}

// In ?fin$0's bailout dispatch for `goto local_done` (seh.finally.bailout.case),
// the active NonTrivial(1) return object MUST be destroyed before jumping to
// local_done!
// CHECK-LABEL: define internal void @"?fin$0@0@local_bailout_in_finally@@"
// CHECK: seh.finally.bailout.case:
// CHECK: {{(call|invoke)}} void @"??1NonTrivial@@QEAA@XZ"(ptr {{.*}}%seh.finally.retval.tmp)
// CHECK: br label %local_done
