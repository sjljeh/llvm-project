// RUN: %clang_cc1 -triple powerpcle-pc-windows-msvc -emit-llvm -o - %s | FileCheck %s

// On PowerPC Windows, C++ instance methods returning structs pass the hidden
// sret pointer BEFORE `this` (r3 = sret, r4 = this).

struct Pair {
  int a;
  int b;
};

struct Foo {
  int base;
  Pair make_pair(int x);
  virtual Pair vmake_pair(int x);
};

// CHECK-LABEL: define dso_local void @"?make_pair@Foo@@QAA?AUPair@@H@Z"(ptr {{.*}}sret(%struct.Pair) align 4 %agg.result, ptr {{.*}}%this, i32 noundef %x)
Pair Foo::make_pair(int x) {
  Pair p = {base, x};
  return p;
}

// CHECK-LABEL: define dso_local void @"?vmake_pair@Foo@@UAA?AUPair@@H@Z"(ptr {{.*}}sret(%struct.Pair) align 4 %agg.result, ptr {{.*}}%this, i32 noundef %x)
Pair Foo::vmake_pair(int x) {
  Pair p = {base + 1, x};
  return p;
}

// CHECK-LABEL: define dso_local void @"?call_methods@@YA?AUPair@@PAUFoo@@H@Z"(ptr {{.*}}sret(%struct.Pair) align 4 %agg.result, ptr noundef %f, i32 noundef %x)
// CHECK: call void @"?make_pair@Foo@@QAA?AUPair@@H@Z"(ptr {{.*}}sret(%struct.Pair) align 4 %agg.result, ptr {{.*}}%{{.*}}, i32 noundef %{{.*}})
Pair call_methods(Foo *f, int x) {
  return f->make_pair(x);
}
