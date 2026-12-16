// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.33 -fcxx-exceptions -fexceptions \
// RUN:   -fasync-exceptions -fms-cxx-eh4 -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,FH4
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.33 -fcxx-exceptions -fexceptions \
// RUN:   -fasync-exceptions -fno-ms-cxx-eh4 -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,FH3
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.33 -fcxx-exceptions -fexceptions \
// RUN:   -fasync-exceptions -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,FH3
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.33 -fcxx-exceptions -fexceptions \
// RUN:   -fasync-exceptions -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,FH3

extern void may_throw();
extern volatile int *g_ptr;
extern volatile int g_sink;

struct Guard {
  Guard() noexcept;
  ~Guard();
};

void eha_noexcept_call() noexcept { may_throw(); }
void eha_noexcept_hw_only() noexcept { g_sink = *g_ptr; }

void eha_noexcept_raii() noexcept {
  Guard g;
  g_sink = *g_ptr;
  may_throw();
}

// Under /EHa, noexcept functions with potentially-throwing calls use
// FuncInfo3/FuncInfo4 NoExcept metadata (without EHs bit) so C++ exceptions
// call std::terminate while async SEH faults can still unwind to outer frames.

// CHECK-LABEL: define dso_local void @"?eha_noexcept_call@@YAXXZ"()
// FH4-SAME: #[[NOEXCEPT:[0-9]+]] personality ptr @__CxxFrameHandler4
// FH3-SAME: #[[NOEXCEPT:[0-9]+]] personality ptr @__CxxFrameHandler3
// CHECK-NOT: cleanuppad
// CHECK: notail call void @"?may_throw@@YAXXZ"()
// CHECK: ret void

// CHECK-LABEL: define dso_local void @"?eha_noexcept_hw_only@@YAXXZ"()
// CHECK-NOT: personality
// CHECK: ret void

// Under /EHa, C++ destructor cleanups and async unwind edges inside noexcept
// functions must be preserved alongside "msvc-cxx-eh-noexcept" so hardware
// faults unwinding through the frame still run destructors.
// CHECK-LABEL: define dso_local void @"?eha_noexcept_raii@@YAXXZ"()
// FH4-SAME: #[[NOEXCEPT]] personality ptr @__CxxFrameHandler4
// FH3-SAME: #[[NOEXCEPT]] personality ptr @__CxxFrameHandler3
// CHECK: invoke void @llvm.seh.scope.begin()
// CHECK:   to label %{{.*}} unwind label %[[EHCLEANUP:[^ ]*]]
// CHECK: invoke void @"?may_throw@@YAXXZ"()
// CHECK:   to label %{{.*}} unwind label %[[EHCLEANUP]]
// CHECK: invoke void @llvm.seh.scope.end()
// CHECK:   to label %{{.*}} unwind label %[[EHCLEANUP]]
// CHECK: call {{.*}}void @"??1Guard@@Q{{EAA|AE}}@XZ"(
// CHECK: ret void
// CHECK: [[EHCLEANUP]]:
// CHECK-NEXT: %[[PAD:[^ ]*]] = cleanuppad within none []
// CHECK: call {{.*}}void @"??1Guard@@Q{{EAA|AE}}@XZ"(ptr {{.*}}%g){{.*}}[ "funclet"(token %[[PAD]]) ]
// CHECK-NEXT: cleanupret from %[[PAD]] unwind to caller

// CHECK: attributes #[[NOEXCEPT]] = { {{.*}}"msvc-cxx-eh-noexcept"
