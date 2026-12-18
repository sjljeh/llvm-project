// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,X86
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,X64
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,ARM64
// RUN: %clang_cc1 -triple thumbv7a-pc-windows-msvc -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,ARM32

// On the Microsoft C++ ABI, allocation and deallocation functions
// (operator new/new[]/delete/delete[]) take non-trivially-copyable by-value
// arguments indirectly by hidden pointer (never inalloca on x86-32) and leave
// destruction to the caller across all Windows targets. Thus placement new
// constructs the placement argument once, passes its address to both operator
// new and (if the constructor throws) operator delete, and destroys it once in
// the caller after operator delete returns.

using size_t = __SIZE_TYPE__;

struct Tag {
  int v;
  Tag(int x);
  Tag(const Tag &);
  ~Tag();
};

struct MoveOnly {
  int v;
  MoveOnly(int x);
  MoveOnly(const MoveOnly &) = delete;
  MoveOnly(MoveOnly &&);
  ~MoveOnly();
};

void *operator new(size_t sz, Tag t);
void operator delete(void *p, Tag t) noexcept;
void *operator new[](size_t sz, Tag t);
void operator delete[](void *p, Tag t) noexcept;
void *operator new(size_t sz, MoveOnly m);
void operator delete(void *p, MoveOnly m) noexcept;

// Verify that an ordinary function with the same signature still uses inalloca
// on x86-32 (CGFunctionInfo profiling must distinguish alloc/dealloc functions).
void *normal_fn(size_t sz, Tag t);

struct DefinedAlloc {
  DefinedAlloc();
  static void *operator new(size_t sz, Tag t) noexcept;
  static void operator delete(void *p, Tag t) noexcept;
};

// Callee definitions must NOT destroy their by-value Tag parameter or mark it
// dead_on_return.
// X86-LABEL: define dso_local noundef ptr @"??2DefinedAlloc@@SAPAXIUTag@@@Z"(i32 noundef %sz, ptr nofreeobj noundef align 4 dereferenceable(4) %t)
// X64-LABEL: define dso_local noundef ptr @"??2DefinedAlloc@@SAPEAX_KUTag@@@Z"(i64 noundef %sz, ptr nofreeobj noundef align 4 dereferenceable(4) %t)
// ARM64-LABEL: define dso_local noundef ptr @"??2DefinedAlloc@@SAPEAX_KUTag@@@Z"(i64 noundef %sz, ptr nofreeobj noundef align 4 dereferenceable(4) %t)
// ARM32-LABEL: define dso_local arm_aapcs_vfpcc noundef ptr @"??2DefinedAlloc@@SAPAXIUTag@@@Z"(i32 noundef %sz, ptr nofreeobj noundef align 4 dereferenceable(4) %t)
// CHECK-NOT: dead_on_return
// CHECK-NOT: @"??1Tag@@
// CHECK: ret ptr null
void *DefinedAlloc::operator new(size_t sz, Tag t) noexcept { return nullptr; }

// X86-LABEL: define dso_local void @"??3DefinedAlloc@@SAXPAXUTag@@@Z"(ptr noundef %p, ptr nofreeobj noundef align 4 dereferenceable(4) %t)
// X64-LABEL: define dso_local void @"??3DefinedAlloc@@SAXPEAXUTag@@@Z"(ptr noundef %p, ptr nofreeobj noundef align 4 dereferenceable(4) %t)
// ARM64-LABEL: define dso_local void @"??3DefinedAlloc@@SAXPEAXUTag@@@Z"(ptr noundef %p, ptr nofreeobj noundef align 4 dereferenceable(4) %t)
// ARM32-LABEL: define dso_local arm_aapcs_vfpcc void @"??3DefinedAlloc@@SAXPAXUTag@@@Z"(ptr noundef %p, ptr nofreeobj noundef align 4 dereferenceable(4) %t)
// CHECK-NOT: dead_on_return
// CHECK-NOT: @"??1Tag@@
// CHECK: ret void
void DefinedAlloc::operator delete(void *p, Tag t) noexcept {}

struct Thrower {
  Thrower();
  ~Thrower();
};

// CHECK-LABEL: define dso_local {{.*}}ptr @"?test_scalar@@
// X86-NOT: alloca inalloca
// CHECK: %[[TAG:agg\.tmp[0-9]*]] = alloca %struct.Tag, align 4
// CHECK: call {{.*}}@"??0Tag@@{{.*}}"(ptr {{.*}}%[[TAG]], i32 noundef 42)
// CHECK: %[[MEM:.*]] = invoke {{.*}}ptr @"??2@{{.*}}"({{i32|i64}} noundef {{1|4}}, ptr nofreeobj noundef align 4 dereferenceable(4) %[[TAG]])
// CHECK-NOT: inalloca
// CHECK: call {{.*}}@"??1Tag@@{{.*}}"(ptr {{.*}}%[[TAG]])
// CHECK: %[[CP1:.*]] = cleanuppad within none []
// CHECK: call {{.*}}void @"??3@{{.*}}"(ptr noundef %[[MEM]], ptr nofreeobj noundef align 4 dereferenceable(4) %[[TAG]]) {{.*}}[ "funclet"(token %[[CP1]]) ]
// CHECK: %[[CP2:.*]] = cleanuppad within none []
// CHECK: call {{.*}}@"??1Tag@@{{.*}}"(ptr {{.*}}%[[TAG]]) {{.*}}[ "funclet"(token %[[CP2]]) ]
Thrower *test_scalar() {
  return new (Tag(42)) Thrower();
}

// CHECK-LABEL: define dso_local {{.*}}ptr @"?test_array@@
// X86-NOT: alloca inalloca
// CHECK: %[[ATAG:agg\.tmp[0-9]*]] = alloca %struct.Tag, align 4
// CHECK: %[[AMEM:.*]] = invoke {{.*}}ptr @"??_U@{{.*}}"({{i32|i64}} noundef {{[0-9]+}}, ptr nofreeobj noundef align 4 dereferenceable(4) %[[ATAG]])
// CHECK: call {{.*}}@"??1Tag@@{{.*}}"(ptr {{.*}}%[[ATAG]])
// CHECK: call {{.*}}void @"??_V@{{.*}}"(ptr noundef %[[AMEM]], ptr nofreeobj noundef align 4 dereferenceable(4) %[[ATAG]])
// CHECK: call {{.*}}@"??1Tag@@{{.*}}"(ptr {{.*}}%[[ATAG]])
Thrower *test_array() {
  return new (Tag(77)) Thrower[3]();
}

// CHECK-LABEL: define dso_local {{.*}}ptr @"?test_moveonly@@
// X86-NOT: alloca inalloca
// CHECK: %[[MTAG:agg\.tmp[0-9]*]] = alloca %struct.MoveOnly, align 4
// CHECK: invoke {{.*}}ptr @"??2@{{.*}}MoveOnly{{.*}}"({{i32|i64}} noundef {{1|4}}, ptr nofreeobj noundef align 4 dereferenceable(4) %[[MTAG]])
// CHECK: call {{.*}}void @"??3@{{.*}}MoveOnly{{.*}}"(ptr noundef {{.*}}, ptr nofreeobj noundef align 4 dereferenceable(4) %[[MTAG]])
// CHECK: call {{.*}}@"??1MoveOnly@@{{.*}}"(ptr {{.*}}%[[MTAG]])
Thrower *test_moveonly() {
  return new (MoveOnly(9)) Thrower();
}

// CHECK-LABEL: define dso_local {{.*}}ptr @"?test_defined_alloc@@
// X86: call noundef ptr @"??2DefinedAlloc@@SAPAXIUTag@@@Z"(i32 noundef 1, ptr nofreeobj noundef align 4 dereferenceable(4)
DefinedAlloc *test_defined_alloc() {
  return new (Tag(5)) DefinedAlloc();
}

// CHECK-LABEL: define dso_local {{.*}}ptr @"?test_normal_fn@@
// X86: alloca inalloca <{ i32, %struct.Tag }>, align 4
// X86: call noundef ptr @"?normal_fn@@YAPAXIUTag@@@Z"(ptr inalloca(<{ i32, %struct.Tag }>)
void *test_normal_fn() {
  return normal_fn(16, Tag(3));
}

// Inline class-member static operator new/delete are arranged via
// arrangeCXXMethodDeclaration (e.g. from GetAddrOfGlobal on deferred emission).
// Verify they never use inalloca or drop arguments on x86-32.
struct InlineMemberAlloc {
  InlineMemberAlloc();
  static void *operator new(size_t sz, int a, Tag t, int b) noexcept {
    return nullptr;
  }
  static void operator delete(void *p, int a, Tag t, int b) noexcept {}
};

// CHECK-LABEL: define dso_local {{.*}}ptr @"?test_inline_member_new@@
// X86-NOT: alloca inalloca
// X86: call noundef ptr @"??2InlineMemberAlloc@@SAPAXIHUTag@@H@Z"(i32 noundef 1, i32 noundef 11, ptr nofreeobj noundef align 4 dereferenceable(4) %{{.*}}, i32 noundef 33)
// X86: call void @"??3InlineMemberAlloc@@SAXPAXHUTag@@H@Z"(ptr noundef %{{.*}}, i32 noundef 11, ptr nofreeobj noundef align 4 dereferenceable(4) %{{.*}}, i32 noundef 33)
InlineMemberAlloc *test_inline_member_new() {
  return new (11, Tag(22), 33) InlineMemberAlloc();
}

// X86-LABEL: define linkonce_odr dso_local noundef ptr @"??2InlineMemberAlloc@@SAPAXIHUTag@@H@Z"(i32 noundef %sz, i32 noundef %a, ptr nofreeobj noundef align 4 dereferenceable(4) %t, i32 noundef %b)
// X64-LABEL: define linkonce_odr dso_local noundef ptr @"??2InlineMemberAlloc@@SAPEAX_KHUTag@@H@Z"(i64 noundef %sz, i32 noundef %a, ptr nofreeobj noundef align 4 dereferenceable(4) %t, i32 noundef %b)
// ARM64-LABEL: define linkonce_odr dso_local noundef ptr @"??2InlineMemberAlloc@@SAPEAX_KHUTag@@H@Z"(i64 noundef %sz, i32 noundef %a, ptr nofreeobj noundef align 4 dereferenceable(4) %t, i32 noundef %b)
// ARM32-LABEL: define linkonce_odr dso_local arm_aapcs_vfpcc noundef ptr @"??2InlineMemberAlloc@@SAPAXIHUTag@@H@Z"(i32 noundef %sz, i32 noundef %a, ptr nofreeobj noundef align 4 dereferenceable(4) %t, i32 noundef %b)
// CHECK-NOT: dead_on_return
// CHECK-NOT: @"??1Tag@@
// CHECK: ret ptr null

// X86-LABEL: define linkonce_odr dso_local void @"??3InlineMemberAlloc@@SAXPAXHUTag@@H@Z"(ptr noundef %p, i32 noundef %a, ptr nofreeobj noundef align 4 dereferenceable(4) %t, i32 noundef %b)
// X64-LABEL: define linkonce_odr dso_local void @"??3InlineMemberAlloc@@SAXPEAXHUTag@@H@Z"(ptr noundef %p, i32 noundef %a, ptr nofreeobj noundef align 4 dereferenceable(4) %t, i32 noundef %b)
// ARM64-LABEL: define linkonce_odr dso_local void @"??3InlineMemberAlloc@@SAXPEAXHUTag@@H@Z"(ptr noundef %p, i32 noundef %a, ptr nofreeobj noundef align 4 dereferenceable(4) %t, i32 noundef %b)
// ARM32-LABEL: define linkonce_odr dso_local arm_aapcs_vfpcc void @"??3InlineMemberAlloc@@SAXPAXHUTag@@H@Z"(ptr noundef %p, i32 noundef %a, ptr nofreeobj noundef align 4 dereferenceable(4) %t, i32 noundef %b)
// CHECK-NOT: dead_on_return
// CHECK-NOT: @"??1Tag@@
// CHECK: ret void

// CHECK-LABEL: define dso_local {{.*}}void @"?test_inline_member_direct_delete@@
// X86-NOT: alloca inalloca
// X86: call void @"??3InlineMemberAlloc@@SAXPAXHUTag@@H@Z"(ptr noundef %{{.*}}, i32 noundef 44, ptr nofreeobj noundef align 4 dereferenceable(4) %{{.*}}, i32 noundef 66)
void test_inline_member_direct_delete(void *p) {
  InlineMemberAlloc::operator delete(p, 44, Tag(55), 66);
}
