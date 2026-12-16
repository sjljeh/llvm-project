// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -Wno-jump-seh-finally -emit-llvm -O1 -disable-llvm-passes -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 %s -triple i686-pc-windows-msvc -fms-extensions \
// RUN:   -Wno-jump-seh-finally -emit-llvm -O1 -disable-llvm-passes -o - \
// RUN:   | FileCheck %s --check-prefix=X86

void use(int);
void fail(void) __attribute__((noreturn));

int break_from_finally(int value) {
  while (value > 0) {
    __try {
      --value;
    } __finally {
      if (value == 2)
        break;
    }
  }
  return value;
}

// CHECK-LABEL: define dso_local i32 @break_from_finally(
// CHECK: invoke void @"?fin$0@0@break_from_finally@@"(
// CHECK: %[[DEST:.+]] = load i32, ptr %{{.+}}
// CHECK: switch i32 %[[DEST]], label %{{.+}} [
// CHECK-NEXT: i32 1, label %[[BREAK:.+]]
// CHECK: [[BREAK]]:
// CHECK: br label %[[EXIT:.+]]
// CHECK: [[EXIT]]:
// CHECK: ret i32

// CHECK-LABEL: define internal void @"?fin$0@0@break_from_finally@@"(
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void

// CHECK-LABEL: define linkonce_odr dso_local i32 @__clang_seh_local_unwind_filter(ptr noundef %0, ptr noundef %1) #{{[0-9]+}} comdat {
// CHECK: ret i32 0
// X86-LABEL: define linkonce_odr dso_local i32 @__clang_seh_local_unwind_filter() #{{[0-9]+}} comdat {
// X86: ret i32 0

int continue_from_finally(int value) {
  for (int index = 0; index != 4; ++index) {
    __try {
      use(index);
    } __finally {
      if (index == value)
        continue;
    }
    use(10);
  }
  return value;
}

// CHECK-LABEL: define dso_local i32 @continue_from_finally(
// CHECK: invoke void @"?fin$0@0@continue_from_finally@@"(
// CHECK: switch i32 %{{.+}}, label %{{.+}} [
// CHECK-NEXT: i32 1, label %[[CONTINUE:.+]]
// CHECK: [[CONTINUE]]:
// CHECK: br label %[[INC:.+]]
// CHECK: [[INC]]:
// CHECK: add nsw i32

// CHECK-LABEL: define internal void @"?fin$0@0@continue_from_finally@@"(
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void

int goto_from_finally(int value) {
  __try {
    use(value);
  } __finally {
    if (value)
      goto done;
  }
  value = 0;
done:
  return value;
}

// CHECK-LABEL: define dso_local i32 @goto_from_finally(
// CHECK: invoke void @"?fin$0@0@goto_from_finally@@"(
// CHECK: switch i32 %{{.+}}, label %{{.+}} [
// CHECK-NEXT: i32 1, label %[[GOTO:.+]]
// CHECK: [[GOTO]]:
// CHECK: br label %[[DONE:.+]]
// CHECK: [[DONE]]:
// CHECK: ret i32

// CHECK-LABEL: define internal void @"?fin$0@0@goto_from_finally@@"(
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void

void internal_jumps(int value) {
  __try {
    use(value);
  } __finally {
  again:
    while (value) {
      if (--value)
        continue;
      break;
    }
    if (value)
      goto again;
  }
}

// Internal jumps remain entirely in the outlined helper and need no parent
// bailout slot.
// CHECK-LABEL: define dso_local void @internal_jumps(
// CHECK-NOT: switch i32
// CHECK: ret void
// CHECK-LABEL: define internal void @"?fin$0@0@internal_jumps@@"(
// CHECK-NOT: store i32 1
// CHECK: ret void

void nested_break_from_finally(int value) {
  while (value) {
    __try {
      use(value);
    } __finally {
      __try {
        use(value);
      } __finally {
        if (value)
          break;
      }
    }
    use(0);
  }
}

// The inner helper propagates the bailout through the immediate outer helper's
// bailout slot, and chains frame pointers to recover host variables.
// CHECK-LABEL: define dso_local void @nested_break_from_finally(
// CHECK: call void (...) @llvm.localescape(ptr %{{.+}}, ptr %{{.+}})
// CHECK-LABEL: define internal void @"?fin$0@0@nested_break_from_finally@@"(
// CHECK: call ptr @llvm.localrecover(ptr @nested_break_from_finally, ptr %frame_pointer, i32 1)
// CHECK: call void (...) @llvm.localescape(ptr %frame_pointer.addr, ptr %seh.finally.bailout{{.*}})
// CHECK: %[[FIN0_FP:.*]] = call ptr @llvm.localaddress()
// CHECK: invoke void @"?fin$1@0@nested_break_from_finally@@"(i8 noundef 0, ptr noundef %[[FIN0_FP]])
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void
// CHECK-LABEL: define internal void @"?fin$1@0@nested_break_from_finally@@"(
// CHECK: %[[FP_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?fin$0@0@nested_break_from_finally@@", ptr %frame_pointer, i32 0)
// CHECK: %[[HOST_FP:.*]] = load ptr, ptr %[[FP_SLOT]]
// CHECK: call ptr @llvm.localrecover(ptr @nested_break_from_finally, ptr %[[HOST_FP]], i32 0)
// CHECK: call ptr @llvm.localrecover(ptr @"?fin$0@0@nested_break_from_finally@@", ptr %frame_pointer, i32 1)
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void

int return_from_finally(int value) {
  __try {
    use(value);
  } __finally {
    if (value)
      return 7;
  }
  return 3;
}

// CHECK-LABEL: define dso_local i32 @return_from_finally(
// CHECK: invoke void @"?fin$0@0@return_from_finally@@"(
// CHECK: switch i32 %{{.+}}, label %{{.+}} [
// CHECK-NEXT: i32 1, label %[[RETURN:.+]]
// CHECK: [[RETURN]]:
// CHECK: br label %[[RETURN_BLOCK:.+]]
// CHECK: invoke void @llvm.seh.localunwind()
// CHECK: catchswitch within none [label %[[LOCAL_UNWIND:.+]]] unwind to caller
// CHECK: [[LOCAL_UNWIND]]:
// CHECK: catchpad within %{{.+}} [ptr @__clang_seh_local_unwind_filter]
// CHECK: catchret from %{{.+}} to label %[[LOCAL_UNWIND_RESUME:.+]]
// CHECK: [[LOCAL_UNWIND_RESUME]]:
// CHECK: switch i32
// CHECK: [[RETURN_BLOCK]]:
// CHECK: load i32, ptr %{{.+}}
// CHECK-NEXT: ret i32

// CHECK-LABEL: define internal void @"?fin$0@0@return_from_finally@@"(
// CHECK: store i32 7, ptr %{{.+}}
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void

int nested_return_from_finally(int value) {
  __try {
    use(value);
  } __finally {
    __try {
      use(value);
    } __finally {
      if (value)
        return 11;
    }
  }
  return 5;
}

// The return value uses the root host function's frame (recovered via the
// frame pointer chain), while each bailout slot lives in its immediate parent.
// CHECK-LABEL: define internal void @"?fin$0@0@nested_return_from_finally@@"(
// CHECK: call ptr @llvm.localrecover(ptr @nested_return_from_finally, ptr %frame_pointer, i32 1)
// CHECK: call ptr @llvm.localrecover(ptr @nested_return_from_finally, ptr %frame_pointer, i32 2)
// CHECK: call void (...) @llvm.localescape(ptr %frame_pointer.addr, ptr %seh.finally.bailout{{.*}})
// CHECK: %[[RET_FP0:.*]] = call ptr @llvm.localaddress()
// CHECK: invoke void @"?fin$1@0@nested_return_from_finally@@"(i8 noundef 0, ptr noundef %[[RET_FP0]])
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void
// CHECK-LABEL: define internal void @"?fin$1@0@nested_return_from_finally@@"(
// CHECK: %[[RET_FP_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?fin$0@0@nested_return_from_finally@@", ptr %frame_pointer, i32 0)
// CHECK: %[[RET_HOST_FP:.*]] = load ptr, ptr %[[RET_FP_SLOT]]
// CHECK: call ptr @llvm.localrecover(ptr @nested_return_from_finally, ptr %[[RET_HOST_FP]], i32 0)
// CHECK: call ptr @llvm.localrecover(ptr @"?fin$0@0@nested_return_from_finally@@", ptr %frame_pointer, i32 1)
// CHECK: call ptr @llvm.localrecover(ptr @nested_return_from_finally, ptr %[[RET_HOST_FP]], i32 2)
// CHECK: store i32 11, ptr %{{.+}}
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void

// X86-LABEL: define internal void @"?fin$0@0@nested_return_from_finally@@"(
// X86: [[NESTED_DISPATCH:seh\.finally\.bailout\.dispatch[^:]*]]:
// X86: switch i32 %{{.+}}, label %{{.+}} [
// X86: catchpad within %{{.+}} [ptr @__clang_seh_local_unwind_filter]
// X86: catchret from %{{.+}} to label %[[NESTED_DISPATCH]]

int return_from_noreturn_finally(void) {
  __try {
    fail();
  } __finally {
    return 9;
  }
}

// X86-LABEL: define dso_local i32 @return_from_noreturn_finally(
// X86: [[NORETURN_DISPATCH:seh\.finally\.bailout\.dispatch[^:]*]]:
// X86: switch i32 %{{.+}}, label %{{.+}} [
// X86: invoke void @llvm.seh.localunwind()
// X86: catchpad within %{{.+}} [ptr @__clang_seh_local_unwind_filter]
// X86: catchret from %{{.+}} to label %[[NORETURN_DISPATCH]]

struct Big {
  int a[8];
};

struct Big nested_sret_return_from_finally(int value) {
  struct Big res = {1, 2, 3, 4, 5, 6, 7, 8};
  struct Big fallback = {0, 2, 3, 4, 5, 6, 7, 8};
  __try {
    use(value);
  } __finally {
    __try {
      use(value);
    } __finally {
      if (value)
        return res;
    }
  }
  return fallback;
}

// CHECK-LABEL: define dso_local void @nested_sret_return_from_finally(
// CHECK-LABEL: define internal void @"?fin$0@0@nested_sret_return_from_finally@@"(
// CHECK: call ptr @llvm.localrecover(ptr @nested_sret_return_from_finally, ptr %frame_pointer,
// CHECK: load ptr, ptr %{{.+}}
// CHECK: invoke void @"?fin$1@0@nested_sret_return_from_finally@@"(
// CHECK-LABEL: define internal void @"?fin$1@0@nested_sret_return_from_finally@@"(
// CHECK: %[[SRET_FP_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?fin$0@0@nested_sret_return_from_finally@@", ptr %frame_pointer, i32 0)
// CHECK: %[[SRET_HOST_FP:.*]] = load ptr, ptr %[[SRET_FP_SLOT]]
// CHECK: call ptr @llvm.localrecover(ptr @nested_sret_return_from_finally, ptr %[[SRET_HOST_FP]],
// CHECK: load ptr, ptr %{{.+}}
// CHECK: call void @llvm.memcpy
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void

int return_expr_local_goto_in_finally(int value) {
  __try {
    use(value);
  } __finally {
    if (value)
      return ({
        if (value == 1)
          goto stay;
        42;
      });
  stay:
    use(99);
  }
  return 0;
}

// Bailout code must only be stored after evaluating the return expression, so a
// local jump out of the return expression does not poison the bailout slot.
// CHECK-LABEL: define internal void @"?fin$0@0@return_expr_local_goto_in_finally@@"(
// CHECK: icmp eq i32 %{{.+}}, 1
// CHECK: br i1 %{{.+}}, label %[[THEN:.+]], label %[[ELSE:.+]]
// CHECK: [[THEN]]:
// CHECK-NEXT: br label %stay
// CHECK: [[ELSE]]:
// CHECK: store i32 42, ptr %{{.+}}
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: stay:
// CHECK: call void @use(i32 noundef 99)

struct Big local_sret_return_from_finally(int value) {
  __try {
    use(value);
  } __finally {
    if (value) {
      struct Big local = {11, 22, 33, 44, 55, 66, 77, 88};
      return local;
    }
  }
  struct Big fallback = {0};
  return fallback;
}

// A local aggregate declared inside __finally must not be NRVO-allocated in the
// outlined helper's invalid ReturnValue slot; it must allocate locally and copy
// into the recovered parent sret slot.
// CHECK-LABEL: define dso_local void @local_sret_return_from_finally(
// CHECK-LABEL: define internal void @"?fin$0@0@local_sret_return_from_finally@@"(
// CHECK: call ptr @llvm.localrecover(ptr @local_sret_return_from_finally, ptr %frame_pointer,
// CHECK: %agg.result = load ptr, ptr %{{.+}}
// CHECK: %local = alloca %struct.Big, align 4
// CHECK: call void @llvm.memcpy.p0.p0.i64(ptr align 4 %agg.result, ptr align 4 %local, i64 32, i1 false)
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void

int leave_from_finally(int cond) {
  int res = 0;
  __try {
    __try {
      use(1);
    } __finally {
      if (cond)
        __leave;
    }
    res = 2;
  } __except (1) {
    res = -1;
  }
  return res;
}

// __leave out of __finally targeting an enclosing __try routes through the
// bailout slot instead of emitting unreachable.
// CHECK-LABEL: define dso_local i32 @leave_from_finally(
// CHECK: invoke void @"?fin$0@0@leave_from_finally@@"(
// CHECK: switch i32 %{{.+}}, label %{{.+}} [
// CHECK-NEXT: i32 1, label %[[LEAVE_B:.+]]
// CHECK: [[LEAVE_B]]:
// CHECK: br label %[[TRY_LEAVE:.+]]
// CHECK: store volatile i32 2, ptr %res
// CHECK: [[TRY_LEAVE]]:
// CHECK: invoke void @llvm.seh.try.end()
// CHECK-LABEL: define internal void @"?fin$0@0@leave_from_finally@@"(
// CHECK: store i32 1, ptr %{{.+}}
// CHECK-NOT: unreachable
// CHECK: ret void

int leave_inner_try_in_finally(int cond) {
  int res = 0;
  __try {
    __try {
      use(1);
    } __finally {
      __try {
        if (cond)
          __leave;
        use(2);
      } __except (1) {
        use(3);
      }
    }
    res = 4;
  } __except (1) {
    res = -1;
  }
  return res;
}

// __leave inside a nested __try within __finally stays local to that helper
// and does not require a bailout slot in the parent.
// CHECK-LABEL: define dso_local i32 @leave_inner_try_in_finally(
// CHECK-NOT: seh.finally.bailout
// CHECK: {{call|invoke}} void @"?fin$0@0@leave_inner_try_in_finally@@"(
// CHECK-LABEL: define internal void @"?fin$0@0@leave_inner_try_in_finally@@"(
// CHECK: invoke void @llvm.seh.try.end()

int forward_goto_nested_finally_no_loop(int cond) {
  int res = 0;
  __try {
    __try {
      if (cond)
        return 10;
    } __finally {
      res += 1;
      if (cond)
        goto escape;
    }
  } __finally {
    res += 10;
  }
escape:
  return res + 100;
}

// Forward goto escaping an inner __finally across an enclosing __finally must
// not be threaded back into the inner __finally's cleanup entry (which would
// create an infinite loop).
// CHECK-LABEL: define dso_local i32 @forward_goto_nested_finally_no_loop(
// CHECK: %[[FIN1_B:.+]] = load {{(volatile )?}}i32, ptr %seh.finally.bailout
// CHECK: switch i32 %[[FIN1_B]], label %{{.+}} [
// CHECK-NEXT: i32 1, label %[[B_ESC:.+]]
// CHECK: [[B_ESC]]:
// CHECK: store i32 {{[0-9]+}}, ptr %cleanup.dest.slot
// CHECK-NEXT: br label %[[OUTER_FIN_CLEANUP:[^ ]+]]
// CHECK: [[OUTER_FIN_CLEANUP]]:
// CHECK: call void @"?fin$0@0@forward_goto_nested_finally_no_loop@@"(
// CHECK-NOT: invoke void @"?fin$1@0@forward_goto_nested_finally_no_loop@@"(
// CHECK: switch i32 %{{.+}}, label %{{.+}} [
// CHECK: label %escape
