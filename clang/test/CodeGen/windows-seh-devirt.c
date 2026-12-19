// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck %s

// Verify that address-taken internal helpers reachable via an indirect call
// inside a non-/EHa __try block are upgraded by lowerTrappingSEHCallGraph
// before ArgumentPromotion/IPSCCP can hoist plain loads or fold UB.

static int helper_deref(int *p) { return *p; }
static int (*get_fn(void))(int *) { return helper_deref; }

static int helper_div(int a, int b) { return a / b; }
static int (*get_div_fn(void))(int, int) { return helper_div; }

static int unrelated_helper(int a, int b) { return a + b; }

// CHECK-LABEL: define dso_local i32 @test_devirt_seh(
// CHECK-NOT:   load i32, ptr null
// CHECK:       invoke fastcc i32 @helper_deref(ptr noundef null)
int test_devirt_seh(void) {
  __try {
    return get_fn()((int *)0);
  } __except (1) {
    return 42;
  }
}

// CHECK-LABEL: define dso_local i32 @test_devirt_div(
// CHECK-NOT:   unreachable
// CHECK:       invoke fastcc i32 @helper_div(i32 noundef %{{.*}}, i32 noundef 0)
int test_devirt_div(int a) {
  __try {
    return get_div_fn()(a, 0);
  } __except (1) {
    return 43;
  }
}

// Non-address-taken helper outside __try is unaffected.
// CHECK-LABEL: define dso_local i32 @call_unrelated(
// CHECK:       add nsw i32 %b, %a
int call_unrelated(int a, int b) {
  return unrelated_helper(a, b);
}

// CHECK-LABEL: define internal fastcc i32 @helper_deref(
// CHECK-SAME:  #[[HELPER_ATTR:[0-9]+]]
// CHECK:       call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)

// CHECK-LABEL: define internal fastcc i32 @helper_div(
// CHECK-SAME:  #[[HELPER_ATTR]]
// CHECK:       call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)

// CHECK: attributes #[[HELPER_ATTR]] = { {{.*}}null_pointer_is_valid{{.*}}"trapping-eh"{{.*}} }
// CHECK-NOT: nounwind
