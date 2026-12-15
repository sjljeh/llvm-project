// RUN: %clang_cc1 -triple aarch64-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-windows-msvc -fms-extensions -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=ABI23

// On native Windows ARM64, __vectorcall preserves 'Q' calling-convention
// mangling while lowering to the default C calling convention in LLVM IR.
// CHECK: define dso_local void @"?vc_fn@@YQXH@Z"(i32 noundef %x)
// ABI23: define dso_local void @"?vc_fn@@YAXH@Z"(i32 noundef %x)
void __vectorcall vc_fn(int x) {}

struct S {
  void __vectorcall vc_method(int x);
};

// CHECK: define dso_local void @"?vc_method@S@@QEAQXH@Z"(ptr noundef nonnull align 1 dereferenceable(1) %this, i32 noundef %x)
// ABI23: define dso_local void @"?vc_method@S@@QEAAXH@Z"(ptr noundef nonnull align 1 dereferenceable(1) %this, i32 noundef %x)
void __vectorcall S::vc_method(int x) {}
