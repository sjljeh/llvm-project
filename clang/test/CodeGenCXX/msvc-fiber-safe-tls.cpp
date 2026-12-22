// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -fms-compatibility-version=19.33 -ffiber-safe-tls -emit-llvm -o - %s | FileCheck %s

int init_val();
void switch_fiber();

struct DynInit {
  int x;
  DynInit();
};
thread_local DynInit g_dyn_tls;

// Global thread_local with dynamic init uses @__tls_guard under VS 2019 16.5+;
// both @__tls_guard and @g_dyn_tls must be wrapped in @llvm.threadlocal.address
// under -ffiber-safe-tls so they are reloaded after fiber switches.
// CHECK-LABEL: define dso_local noundef i32 @"?test_dyn_tls@@YAHXZ"()
// CHECK-SAME: #[[GT:[0-9]+]]
// CHECK: call ptr @llvm.threadlocal.address.p0(ptr @__tls_guard)
// CHECK: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @"?g_dyn_tls@@3UDynInit@@A")
// CHECK: call void @"?switch_fiber@@YAXXZ"()
// CHECK: call ptr @llvm.threadlocal.address.p0(ptr @__tls_guard)
// CHECK: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @"?g_dyn_tls@@3UDynInit@@A")
int test_dyn_tls() {
  int a = g_dyn_tls.x;
  switch_fiber();
  int b = g_dyn_tls.x;
  return a + b;
}

// Function-local thread_local with dynamic init uses a TLS guard bit; both
// the guard and the variable must be wrapped in @llvm.threadlocal.address.
// CHECK-LABEL: define dso_local noundef i32 @"?test_local_dyn_tls@@YAHXZ"()
// CHECK-SAME: #[[GT]]
// CHECK: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @"?$S1@?1??test_local_dyn_tls@@YAHXZ@4IA")
// CHECK: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @"?local_tls@?1??test_local_dyn_tls@@YAHXZ@4UDynInit@@A")
int test_local_dyn_tls() {
  thread_local DynInit local_tls;
  int a = local_tls.x;
  switch_fiber();
  return a + local_tls.x;
}

// Extern thread_local with dynamic init also uses @__tls_guard.
extern thread_local DynInit ext_dyn_tls;
// CHECK-LABEL: define dso_local noundef i32 @"?test_extern_dyn_tls@@YAHXZ"()
// CHECK-SAME: #[[GT]]
// CHECK: call ptr @llvm.threadlocal.address.p0(ptr @__tls_guard)
// CHECK: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @"?ext_dyn_tls@@3UDynInit@@A")
// CHECK: call void @"?switch_fiber@@YAXXZ"()
// CHECK: call ptr @llvm.threadlocal.address.p0(ptr @__tls_guard)
// CHECK: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @"?ext_dyn_tls@@3UDynInit@@A")
int test_extern_dyn_tls() {
  int a = ext_dyn_tls.x;
  switch_fiber();
  int b = ext_dyn_tls.x;
  return a + b;
}

// Thread-safe static local @_Init_thread_epoch must also be wrapped.
// CHECK-LABEL: define dso_local noundef i32 @"?test_static_local@@YAHXZ"()
// CHECK-SAME: #[[GT]]
// CHECK: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @_Init_thread_epoch)
int test_static_local() {
  static int s = init_val();
  return s;
}

// CHECK-DAG: attributes #[[GT]] = { {{.*}}"fiber-safe-tls"{{.*}} }
