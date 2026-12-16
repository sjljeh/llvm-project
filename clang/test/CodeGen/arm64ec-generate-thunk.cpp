// RUN: %clang_cc1 -triple arm64ec-pc-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck %s --check-prefix=EC
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck %s --check-prefix=NONEC

extern "C" void _Arm64XGenerateThunk(unsigned int);

extern "C" int gen_exit(int a, double b) {
  _Arm64XGenerateThunk(1);
  return a + (int)b;
}

extern "C" int gen_entry(int a, double b) {
  _Arm64XGenerateThunk(2);
  return a + (int)b;
}

struct S {
  int method(double d);
};

int S::method(double d) {
  _Arm64XGenerateThunk(2);
  return (int)d;
}

extern "C" __declspec(dllexport) int exported_entry(int x) {
  _Arm64XGenerateThunk(2);
  return x;
}

static __forceinline void inlined_entry(void) {
  _Arm64XGenerateThunk(2);
}

extern "C" void call_inlined(void) {
  inlined_entry();
}

static int unused_entry(int x) {
  _Arm64XGenerateThunk(2);
  return x;
}

// EC: define weak_odr dso_local i32 @gen_exit(i32 noundef %a, double noundef %b) local_unnamed_addr #[[EXIT_ATTR:[0-9]+]]
// EC: define weak_odr dso_local i32 @gen_entry(i32 noundef %a, double noundef %b) local_unnamed_addr #[[ENTRY_ATTR:[0-9]+]]
// EC: define weak_odr dso_local noundef i32 @"?method@S@@QEAAHN@Z"(ptr noundef nonnull align 1 dereferenceable(1) %this, double noundef %d) local_unnamed_addr #[[ENTRY_ATTR]]
// EC: define weak_odr dso_local dllexport i32 @exported_entry(i32 noundef %x) local_unnamed_addr #[[ENTRY_ATTR]]
// EC: define dso_local void @call_inlined()
// EC:   tail call void @"?inlined_entry@@YAXXZ"()
// EC: define linkonce_odr dso_local void @"?inlined_entry@@YAXXZ"() local_unnamed_addr #[[INL_ENTRY_ATTR:[0-9]+]]
// EC-NOT: unused_entry
// EC-DAG: attributes #[[EXIT_ATTR]] = {{{.*}} noinline {{.*}}"arm64ec-generate-thunk"="exit"
// EC-DAG: attributes #[[ENTRY_ATTR]] = {{{.*}} noinline {{.*}}"arm64ec-generate-thunk"="entry"
// EC-DAG: attributes #[[INL_ENTRY_ATTR]] = {{{.*}} noinline {{.*}}"arm64ec-generate-thunk"="entry"

// NONEC: define dso_local i32 @gen_exit(
// NONEC:   tail call void @_Arm64XGenerateThunk(i32 1)
// NONEC-NOT: arm64ec-generate-thunk
