// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,PTR64
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,PTR32
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,PTR64
// RUN: %clang_cc1 -triple thumbv7a-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,PTR32

// Verify that outlined SEH __finally and __except filter functions inside
// virtual method overrides of non-primary or virtual bases apply the Microsoft
// ABI prologue 'this' adjustment once when recovering the parent's unadjusted
// 'this' slot.

void may_fault();

struct Base1 {
  int b1;
  virtual ~Base1();
  virtual int f1();
};
struct Base2 {
  int b2;
  virtual ~Base2();
  virtual int f2();
};
struct Derived : Base1, Base2 {
  int d;
  int f2() override;
};

int Derived::f2() {
  volatile int r = 0;
  __try {
    __try {
      may_fault();
    } __finally {
      __try {
        r += b1;
      } __finally {
        r += d;
      }
    }
  } __except (r += d, 1) {
    r += b2;
  }
  return r;
}

// __except filter: applies the prologue 'this' adjustment (-sizeof(Base1)).
// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@f2@Derived@@"
// CHECK: %[[F_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?f2@Derived@@{{.*}}", ptr %{{.*}}, i32 1)
// CHECK: %[[F_RAW:.*]] = load ptr, ptr %[[F_SLOT]]
// PTR64: %this.adjusted = getelementptr inbounds i8, ptr %[[F_RAW]], i64 -16
// PTR32: %this.adjusted = getelementptr inbounds i8, ptr %[[F_RAW]], i32 -8

// Outer __finally: adjusts recovered unadjusted 'this' by -sizeof(Base1) (-16 on 64-bit, -8 on 32-bit).
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@f2@Derived@@"
// CHECK: %[[THIS_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?f2@Derived@@{{.*}}", ptr %{{.*}}, i32 1)
// CHECK: %[[RAW_THIS:.*]] = load ptr, ptr %[[THIS_SLOT]]
// PTR64: %this.adjusted = getelementptr inbounds i8, ptr %[[RAW_THIS]], i64 -16
// PTR32: %this.adjusted = getelementptr inbounds i8, ptr %[[RAW_THIS]], i32 -8

// Nested __finally: recovers the same root 'this' slot and adjusts ONCE (not doubled).
// CHECK-LABEL: define internal {{.*}}void @"?fin$1@0@f2@Derived@@"
// CHECK: %[[N_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?f2@Derived@@{{.*}}", ptr %{{.*}}, i32 1)
// CHECK: %[[N_RAW:.*]] = load ptr, ptr %[[N_SLOT]]
// PTR64: %this.adjusted = getelementptr inbounds i8, ptr %[[N_RAW]], i64 -16
// PTR32: %this.adjusted = getelementptr inbounds i8, ptr %[[N_RAW]], i32 -8
// CHECK-NOT: %this.adjusted{{[0-9]*}} =

struct VBase {
  int vb;
  virtual ~VBase();
  virtual int vf();
};
struct VMid : virtual VBase {
  int vm;
};
struct VDerived : virtual VBase, VMid {
  int vd;
  int vf() override;
};

int VDerived::vf() {
  volatile int r = 0;
  __try {
    __try {
      may_fault();
    } __finally {
      r += vb + vm + vd;
    }
  } __except (r += vd, 1) {
    r += vb;
  }
  return r;
}

// Virtual-base override __except filter and __finally apply the vbase offset adjustment (-24 on 64-bit, -12 on 32-bit).
// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@vf@VDerived@@"
// CHECK: %[[VF_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?vf@VDerived@@{{.*}}", ptr %{{.*}}, i32 1)
// CHECK: %[[VF_RAW:.*]] = load ptr, ptr %[[VF_SLOT]]
// PTR64: %this.adjusted = getelementptr inbounds i8, ptr %[[VF_RAW]], i64 -24
// PTR32: %this.adjusted = getelementptr inbounds i8, ptr %[[VF_RAW]], i32 -12

// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@vf@VDerived@@"
// CHECK: %[[V_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?vf@VDerived@@{{.*}}", ptr %{{.*}}, i32 1)
// CHECK: %[[V_RAW:.*]] = load ptr, ptr %[[V_SLOT]]
// PTR64: %this.adjusted = getelementptr inbounds i8, ptr %[[V_RAW]], i64 -24
// PTR32: %this.adjusted = getelementptr inbounds i8, ptr %[[V_RAW]], i32 -12
