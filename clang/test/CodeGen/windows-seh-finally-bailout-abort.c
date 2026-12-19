// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -Wno-jump-seh-finally -emit-llvm -O0 -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple i686-pc-windows-msvc -fms-extensions \
// RUN:   -Wno-jump-seh-finally -emit-llvm -O0 -o - | FileCheck %s --check-prefix=X86

void raise_exc(void);

// Aborted return inside an outer __finally must stage its return value and
// defer storing the bailout code until after inner cleanups complete so an
// intercepting __except or inner goto leaves bailout == 0 and parent retval
// untouched.
int abort_return_via_except(void) {
  __try {
    return 10;
  } __finally {
    __try {
      __try {
        return 42;
      } __finally {
        raise_exc();
      }
    } __except (1) {
    }
  }
}

// CHECK-LABEL: define internal void @"?fin$0@0@abort_return_via_except@@"(
// CHECK: %seh.finally.retval.tmp = alloca i32, align 4
// CHECK: store volatile i32 42, ptr %seh.finally.retval.tmp, align 4
// CHECK: seh.finally.bailout.exit:
// CHECK: %[[V:.*]] = load i32, ptr %seh.finally.retval.tmp, align 4
// CHECK: store i32 %[[V]], ptr %retval, align 4
// CHECK: store i32 1, ptr %seh.finally.bailout, align 4
// CHECK: br label %return

// X86-LABEL: define internal void @"?fin$0@0@abort_return_via_except@@"(
// X86: seh.finally.bailout.exit:
// X86: store i32 1, ptr %seh.finally.bailout, align 4

// Nested __finally executing `continue` inside a switch inside an outer
// __finally must forward the bailout to the enclosing loop rather than using
// the switch's invalid ContinueBlock.
int continue_in_switch_in_finally(int n) {
  int s = 0;
  for (int i = 0; i < n; ++i) {
    __try {
      s += 1;
    } __finally {
      switch (i) {
      case 1:
        __try {
          s += 2;
        } __finally {
          continue;
        }
      }
    }
  }
  return s;
}

// CHECK-LABEL: define internal void @"?fin$0@0@continue_in_switch_in_finally@@"(
// CHECK: switch i32 %{{.*}}, label %seh.finally.bailout.invalid
// CHECK: seh.finally.bailout.case:
// CHECK: store i32 1, ptr %seh.finally.bailout

// Outbound goto / return inside a __finally nested inside an __except filter
// GNU statement-expression must not emit br label <badref> or clobber host
// ReturnValue; lower them to unreachable.
int goto_and_return_in_filter_finally(int c) {
  __try {
    *(volatile int *)0 = 1;
  } __except (({
    __try {
    } __finally {
      if (c)
        goto out;
      else
        return 42;
    }
    1;
  })) {
  }
out:
  return 0;
}

// CHECK-LABEL: define internal i32 @"?filt$0@0@goto_and_return_in_filter_finally@@"(
// CHECK-NOT: br label %out
// CHECK: unreachable

// Nested SEH helpers capturing a VLA and an invoke-bound VLA inside an active
// EH scope must produce verifier-valid IR (dominating spill allocas and spill
// stores placed in invoke normal destinations).
extern unsigned long long get_n(void);
int nested_vla_and_invoke_bound(int n, int m, int a[n][m]) {
  int r = 0;
  __try {
    r = 1;
  } __finally {
    __try {
      r = 2;
    } __finally {
      r = a[1][2];
    }
  }
  __try {
    int b[get_n()];
    b[0] = 1;
    __try {
      b[0] = 2;
    } __finally {
      r += (int)sizeof(b);
    }
  } __except (1) {
    r = -1;
  }
  return r;
}

// CHECK-LABEL: define dso_local i32 @nested_vla_and_invoke_bound(
// CHECK: %seh.vlasize{{.*}} = alloca
// CHECK: invoke i64 @get_n()
// CHECK: store volatile i64 %{{.*}}, ptr %seh.vlasize
// CHECK-LABEL: define internal void @"?fin$1@0@nested_vla_and_invoke_bound@@"(
// CHECK: call ptr @llvm.localrecover(ptr @nested_vla_and_invoke_bound,
