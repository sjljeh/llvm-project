// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fcxx-exceptions -fexceptions -fms-cxx-eh4 -emit-llvm -o - %s \
// RUN:   | FileCheck %s

struct type_info;
namespace std {
using ::type_info;
}

extern void may_throw();

struct Guard {
  Guard() noexcept;
  ~Guard();
};

struct Base {
  virtual ~Base();
};

struct Derived : Base {};

void rethrow_noexcept() noexcept { throw; }

// CHECK-LABEL: define dso_local void @"?rethrow_noexcept@@YAXXZ"()
// CHECK-SAME: #[[NOEXCEPT:[0-9]+]] personality ptr @__CxxFrameHandler4
// CHECK: notail call void @_CxxThrowException(ptr null, ptr null)

Derived &dyncast_noexcept(Base &b) noexcept {
  return dynamic_cast<Derived &>(b);
}

// CHECK-LABEL: define dso_local {{.*}}ptr @"?dyncast_noexcept@@YAAEAUDerived@@AEAUBase@@@Z"(
// CHECK-SAME: personality ptr @__CxxFrameHandler4
// CHECK: notail call ptr @__RTDynamicCast(

const std::type_info &typeid_noexcept(Base *p) noexcept { return typeid(*p); }

// CHECK-LABEL: define dso_local {{.*}}ptr @"?typeid_noexcept@@YAAEBUtype_info@@PEAUBase@@@Z"(
// CHECK-SAME: personality ptr @__CxxFrameHandler4
// CHECK: notail call ptr @__RTtypeid(

void noexcept_raii() noexcept {
  Guard g;
  may_throw();
}

// Top-level EH cleanups in an FH4 noexcept function are skipped (matching FH3's
// Terminate scope), so no invoke or cleanuppad is emitted.
// CHECK-LABEL: define dso_local void @"?noexcept_raii@@YAXXZ"()
// CHECK-SAME: personality ptr @__CxxFrameHandler4
// CHECK-NOT: invoke
// CHECK-NOT: cleanuppad
// CHECK: notail call void @"?may_throw@@YAXXZ"()
// CHECK: call void @"??1Guard@@QEAA@XZ"(
// CHECK-NOT: cleanuppad
// CHECK: ret void

void noexcept_try_raii() noexcept {
  Guard outer;
  try {
    Guard inner;
    may_throw();
  } catch (...) {
  }
}

// EH cleanups inside a try block within a noexcept function must still run on
// unwind, while the enclosing top-level Guard outside try stays normal-only.
// CHECK-LABEL: define dso_local void @"?noexcept_try_raii@@YAXXZ"()
// CHECK-SAME: personality ptr @__CxxFrameHandler4
// CHECK: invoke void @"?may_throw@@YAXXZ"()
// CHECK:   to label %{{.*}} unwind label %[[EHCLEANUP:[^ ]*]]
// CHECK: [[EHCLEANUP]]:
// CHECK-NEXT: %[[PAD:[^ ]*]] = cleanuppad within none []
// CHECK: call void @"??1Guard@@QEAA@XZ"(ptr {{.*}}%inner){{.*}}[ "funclet"(token %[[PAD]]) ]
// CHECK-NEXT: cleanupret from %[[PAD]] unwind label %[[CATCH:[^ ]*]]
// CHECK: [[CATCH]]:
// CHECK-NEXT: %{{.*}} = catchswitch within none [label %{{.*}}] unwind to caller
// CHECK-NOT: cleanuppad
// CHECK: call void @"??1Guard@@QEAA@XZ"(ptr {{.*}}%outer)
// CHECK: ret void

// CHECK: attributes #[[NOEXCEPT]] = { {{.*}}nounwind{{.*}}"msvc-cxx-eh4-noexcept"
