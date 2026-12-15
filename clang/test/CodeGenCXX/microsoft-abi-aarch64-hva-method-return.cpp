// RUN: %clang_cc1 -triple aarch64-windows-msvc -target-feature +neon -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-windows-msvc -target-feature +neon -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=ABI23

typedef __attribute__((neon_vector_type(4))) float float32x4_t;

struct HVA2 {
  float32x4_t a;
  float32x4_t b;
};

struct HFA2 {
  float a;
  float b;
};

struct NonTrivialHVA {
  float32x4_t a;
  NonTrivialHVA();
  NonTrivialHVA(const NonTrivialHVA &);
};

struct S {
  HVA2 getHVA();
  HFA2 getHFA();
  NonTrivialHVA getNonTrivialHVA();
};

// CHECK-LABEL: define dso_local %struct.HVA2 @"?getHVA@S@@QEAA?AUHVA2@@XZ"(ptr noundef nonnull align 1 dereferenceable(1) %this)
// ABI23-LABEL: define dso_local void @"?getHVA@S@@QEAA?AUHVA2@@XZ"(ptr noundef nonnull align 1 dereferenceable(1) %this, ptr dead_on_unwind inreg noalias writable sret(%struct.HVA2) align 16 %agg.result)
HVA2 S::getHVA() { return {}; }

// CHECK-LABEL: define dso_local void @"?getHFA@S@@QEAA?AUHFA2@@XZ"(ptr noundef nonnull align 1 dereferenceable(1) %this, ptr dead_on_unwind inreg noalias writable sret(%struct.HFA2) align 4 %agg.result)
HFA2 S::getHFA() { return {}; }

// CHECK-LABEL: define dso_local void @"?getNonTrivialHVA@S@@QEAA?AUNonTrivialHVA@@XZ"(ptr noundef nonnull align 1 dereferenceable(1) %this, ptr dead_on_unwind inreg noalias writable sret(%struct.NonTrivialHVA) align 16 %agg.result)
NonTrivialHVA S::getNonTrivialHVA() { return {}; }
