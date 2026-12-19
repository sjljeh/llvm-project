// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fexceptions -emit-llvm -o - %s | FileCheck %s

// Returning an NRVO local inside __try when __finally exits via
// return / goto / break must set seh.finally.retval.active = true (instead of
// skipping it due to !IsNRVORet in CGException.cpp), so __finally's overriding
// return/goto/break destroys the already-constructed NRVO return object.

struct Tracked {
  int id;
  Tracked(int i);
  Tracked(const Tracked &o);
  ~Tracked();
};

Tracked nrvo_overridden_by_finally_return() {
  __try {
    Tracked t1(1);
    return t1;
  } __finally {
    return Tracked(2);
  }
}

Tracked nrvo_aborted_by_finally_goto() {
  __try {
    Tracked t1(1);
    return t1;
  } __finally {
    goto out;
  }
out:
  return Tracked(3);
}

// CHECK-LABEL: define dso_local void @"?nrvo_overridden_by_finally_return@@YA?AUTracked@@XZ"
// CHECK: %seh.finally.retval.active = alloca i1
// CHECK: store {{(volatile )?}}i1 false, ptr %seh.finally.retval.active
// CHECK: call{{.*}}@"??0Tracked@@
// CHECK: store {{(volatile )?}}i1 true, ptr %seh.finally.retval.active

// CHECK-LABEL: define dso_local void @"?nrvo_aborted_by_finally_goto@@YA?AUTracked@@XZ"
// CHECK: %seh.finally.retval.active = alloca i1
// CHECK: store {{(volatile )?}}i1 false, ptr %seh.finally.retval.active
// CHECK: invoke{{.*}}@"??0Tracked@@
// CHECK: store {{(volatile )?}}i1 true, ptr %seh.finally.retval.active
