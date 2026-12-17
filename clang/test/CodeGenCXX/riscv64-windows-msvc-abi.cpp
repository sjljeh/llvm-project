// RUN: %clang_cc1 -triple riscv64-pc-windows-msvc -fms-extensions -fms-compatibility -fcxx-exceptions -fexceptions -emit-llvm -o - %s \
// RUN:   | FileCheck %s

// Verify image-relative 32-bit RVA RTTI (CompleteObjectLocator uses @__ImageBase).
// CHECK-DAG: @"??_R4VDerived@@6B@" = linkonce_odr constant %rtti.CompleteObjectLocator { i32 1, i32 {{[0-9]+}}, i32 {{[0-9]+}}, i32 trunc (i64 sub nuw nsw (i64 ptrtoint (ptr @"??_R0?AUVDerived@@@8" to i64), i64 ptrtoint (ptr @__ImageBase to i64)) to i32)

struct SmallPOD {
  int x;
};

struct Vec4 {
  float x, y, z, w;
};

struct NonTrivial {
  int x;
  NonTrivial(const NonTrivial &o) : x(o.x) {}
  ~NonTrivial();
};

// Free function returning SmallPOD returns directly in a0.
// CHECK-LABEL: define dso_local i32 @"?free_pod@@YA?AUSmallPOD@@XZ"()
SmallPOD free_pod() { return {42}; }

struct S {
  int base;

  // Non-static C++ instance method returning non-HFA POD MUST return via sret
  // with a0 = this, a1 = sret (and NO inreg attribute!).
  // CHECK-LABEL: define linkonce_odr dso_local void @"?get_pod@S@@QEAA?AUSmallPOD@@XZ"(ptr noundef nonnull align 4 dereferenceable(4) %this, ptr dead_on_unwind noalias writable sret(%struct.SmallPOD) align 4 %agg.result)
  SmallPOD get_pod() { return {base}; }

  // Non-static C++ instance method returning trivial non-variadic 1-4 HFA
  // returns directly in fa0..fa3!
  // CHECK-LABEL: define linkonce_odr dso_local [4 x float] @"?get_hfa@S@@QEAA?AUVec4@@XZ"(ptr noundef nonnull align 4 dereferenceable(4) %this)
  Vec4 get_hfa() { return {1.0f, 2.0f, 3.0f, 4.0f}; }

  // Variadic instance method returning HFA must return via sret.
  // CHECK-LABEL: define linkonce_odr dso_local void @"?get_hfa_vararg@S@@QEAA?AUVec4@@HZZ"(ptr noundef nonnull align 4 dereferenceable(4) %this, ptr dead_on_unwind noalias writable sret(%struct.Vec4) align 4 %agg.result, i32 noundef signext %n, ...)
  Vec4 get_hfa_vararg(int n, ...) { return {1.0f, 2.0f, 3.0f, 4.0f}; }
};

// Force instantiation of member functions above.
SmallPOD call_pod(S *s) { return s->get_pod(); }
Vec4 call_hfa(S *s) { return s->get_hfa(); }
Vec4 call_hfa_vararg(S *s) { return s->get_hfa_vararg(1); }

// Non-trivial C++ struct passes and returns indirectly.
// CHECK-LABEL: define dso_local void @"?pass_nontrivial@@YA?AUNonTrivial@@U1@@Z"(ptr dead_on_unwind noalias writable sret(%struct.NonTrivial) align 4 %agg.result, ptr {{.*}}%a)
NonTrivial pass_nontrivial(NonTrivial a) { return a; }

// Virtual member function pointer call emits ??_9 musttail vcall thunk.
struct VBase {
  virtual int f(int x) { return x + 1; }
  virtual int g(int x) { return x + 2; }
};

int call_vmem(VBase *p, int (VBase::*mp)(int), int x) {
  return (p->*mp)(x);
}

int (VBase::*get_vmem())(int) {
  return &VBase::g;
}
// CHECK-LABEL: define linkonce_odr void @"??_9VBase@@$B7AA"(ptr noundef %this, ...)
// CHECK: musttail call void (ptr, ...) {{.*}}(ptr noundef %this1, ...)

// Virtual inheritance + vtordisp + image-relative RTTI CompleteObjectLocator.
struct VRoot {
  int r;
  virtual int id() { return r; }
};

struct VDerived : virtual VRoot {
  int d;
  VDerived() : d(7) {}
  int id() override { return r + d; }
};

VDerived make_vderived() { return VDerived(); }

// C++ try/catch uses __CxxFrameHandler4.
extern void may_throw();
// CHECK-LABEL: define dso_local noundef signext i32 @"?test_cxx_eh@@YAHXZ"() #{{[0-9]+}} personality ptr @__CxxFrameHandler4
int test_cxx_eh() {
  try {
    may_throw();
  } catch (int e) {
    return e;
  }
  return 0;
}
