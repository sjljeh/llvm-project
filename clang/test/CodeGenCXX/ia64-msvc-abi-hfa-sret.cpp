// REQUIRES: ia64-registered-target
// RUN: %clang_cc1 -triple ia64-pc-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck %s --check-prefix=MSVC
// RUN: %clang_cc1 -triple ia64-unknown-linux-gnu -O2 -emit-llvm -o - %s | FileCheck %s --check-prefix=LINUX

struct S4 { int a; };
struct S40 { long long a[5]; };
struct HFA4f { float a, b, c, d; };
struct UnionHFA { union { float a; float b; } u; float c; };
struct AnonHF { struct { float a, b; }; float c; };

struct CtorOnly {
  float a, b;
  CtorOnly() : a(1.0f), b(2.0f) {}
};
struct EmptyBase {};
struct EmptyBaseHFA : EmptyBase { float a, b; };
struct PrivateHFA {
private:
  float a, b;
public:
  float get() const { return a + b; }
};

struct Widget {
  int base;
  S4 m_s4(int x);
  HFA4f m_hfa4(float x);
  S40 m_s40(int x);
};

// MSVC: define dso_local [4 x float] @ret_hfa4f(float noundef %x)
// LINUX: define dso_local [4 x float] @ret_hfa4f(float noundef %x)
extern "C" HFA4f ret_hfa4f(float x) { return {x, x, x, x}; }

// MSVC permits named union fields and unions in HFA (returns in f8..f9).
// MSVC: define dso_local [2 x float] @ret_union_hfa(float noundef %x)
// LINUX: define dso_local [2 x float] @ret_union_hfa(float noundef %x)
extern "C" UnionHFA ret_union_hfa(float x) {
  UnionHFA u;
  u.u.a = x;
  u.c = x;
  return u;
}

// HFA parameters with > 8 elements pass their first 8 elements in f8..f15 and
// the remaining elements in integer/stack slots; returns still use sret (r8).
struct HFA9f { float a[9]; };
// MSVC: define dso_local float @arg_hfa9f([9 x float] %x.coerce)
// LINUX: define dso_local float @arg_hfa9f([9 x float] %x.coerce)
extern "C" float arg_hfa9f(HFA9f x) { return x.a[0] + x.a[7] + x.a[8]; }
// MSVC: define dso_local void @ret_hfa9f(ptr {{.*}}sret(%struct.HFA9f){{.*}}%agg.result, float noundef %x)
// MSVC-NOT: inreg{{.*}}sret(%struct.HFA9f)
extern "C" HFA9f ret_hfa9f(float x) { return {{x, x, x, x, x, x, x, x, x}}; }

union DoubleUnion { double a; double b; };
// MSVC: define dso_local double @arg_double_union([1 x double] %u.coerce)
extern "C" double arg_double_union(DoubleUnion u) { return u.a + 1.0; }
// MSVC: define dso_local [1 x double] @ret_double_union(double noundef %x)
extern "C" DoubleUnion ret_double_union(double x) { DoubleUnion u; u.a = x; return u; }

struct BaseD { double a; };
struct DerivedHFA : BaseD { double b; };
struct CopyAssignHFA {
  double a, b;
  CopyAssignHFA &operator=(const CopyAssignHFA &o) { a = o.a; b = o.b; return *this; }
};
extern "C" void sink_d(double);
extern "C" void sink_i(long long);
struct DtorHFA {
  double a, b;
  ~DtorHFA() { sink_d(a + b); }
};
struct Dtor16 {
  long long a, b;
  ~Dtor16() { sink_i(a + b); }
};
struct Dtor32 {
  long long a[4];
  ~Dtor32() { sink_i(a[0] + a[3]); }
};
struct Dtor80 {
  long long a[10];
  ~Dtor80() { sink_i(a[0] + a[9]); }
};
struct CopyCtorHFA {
  double a, b;
  CopyCtorHFA(double x, double y) : a(x), b(y) {}
  CopyCtorHFA(const CopyCtorHFA &o) : a(o.a), b(o.b) {}
};
struct VirtualHFA {
  double a, b;
  virtual double get() const { return a + b; }
};

// MSVC keeps private fields, non-virtual bases, user default ctors, user
// operator=, and user dtors (with trivial copy) eligible for HFA parameters.
// MSVC: define dso_local float @arg_private_hfa([2 x float] %p.coerce)
extern "C" float arg_private_hfa(PrivateHFA p) { return p.get(); }
// MSVC: define dso_local double @arg_derived_hfa([2 x double] %d.coerce)
extern "C" double arg_derived_hfa(DerivedHFA d) { return d.a + d.b; }
// MSVC: define dso_local float @arg_ctor_only([2 x float] %c.coerce)
extern "C" float arg_ctor_only(CtorOnly c) { return c.a + c.b; }
// MSVC: define dso_local double @arg_copy_assign_hfa([2 x double] %c.coerce)
extern "C" double arg_copy_assign_hfa(CopyAssignHFA c) { return c.a + c.b; }
// MSVC: define dso_local {{(noundef )?}}double @arg_dtor_hfa([2 x double] %d.coerce)
extern "C" double arg_dtor_hfa(DtorHFA d) { return d.a + d.b; }

// Non-HFA records with trivial copy ctor and non-trivial dtor pass by value
// regardless of size (callee destroys them).
// MSVC: define dso_local {{(noundef )?}}i64 @arg_dtor16([2 x i64] %d.coerce)
extern "C" long long arg_dtor16(Dtor16 d) { return d.a + d.b; }
// MSVC: define dso_local {{(noundef )?}}i64 @arg_dtor32([4 x i64] %d.coerce)
extern "C" long long arg_dtor32(Dtor32 d) { return d.a[0] + d.a[3]; }
// MSVC: define dso_local {{(noundef )?}}i64 @arg_dtor80(ptr {{.*}}byval(%struct.Dtor80) align 8 {{.*}}%d)
extern "C" long long arg_dtor80(Dtor80 d) { return d.a[0] + d.a[9]; }

// Non-trivial copy ctors and polymorphic types pass indirectly via pointer.
// MSVC: define dso_local {{(noundef )?}}double @arg_copy_ctor_hfa(ptr {{.*}}%c)
extern "C" double arg_copy_ctor_hfa(CopyCtorHFA c) { return c.a + c.b; }
// MSVC: define dso_local {{(noundef )?}}double @arg_virtual_hfa(ptr {{.*}}%v)
extern "C" double arg_virtual_hfa(VirtualHFA v) { return v.a + v.b; }

// MSVC disqualifies anonymous nested structs from HFA (returns in r8..r9).
// MSVC: define dso_local [2 x i64] @ret_anon_hf(float noundef %x)
// LINUX: define dso_local [3 x float] @ret_anon_hf(float noundef %x)
extern "C" AnonHF ret_anon_hf(float x) {
  AnonHF a;
  a.a = x;
  a.b = x;
  a.c = x;
  return a;
}

// Free POD > 32B uses plain sret (r8), NOT inreg.
// MSVC: define dso_local void @ret_s40(ptr {{.*}}sret(%struct.S40){{.*}}%agg.result, i64 noundef %x)
// MSVC-NOT: inreg{{.*}}sret(%struct.S40)
extern "C" S40 ret_s40(long long x) {
  S40 r = {{x, x, x, x, x}};
  return r;
}

// Non-POD free functions use inreg sret (r32) on MSVC IA-64.
// MSVC: define dso_local void @"?ret_ctor_only@@YA?AUCtorOnly@@H@Z"(ptr {{.*}}inreg {{.*}}sret(%struct.CtorOnly)
CtorOnly ret_ctor_only(int x) {
  CtorOnly c;
  c.a = (float)x;
  return c;
}

// MSVC: define dso_local void @"?ret_empty_base@@YA?AUEmptyBaseHFA@@M@Z"(ptr {{.*}}inreg {{.*}}sret(%struct.EmptyBaseHFA)
EmptyBaseHFA ret_empty_base(float x) {
  EmptyBaseHFA e;
  e.a = x;
  e.b = x;
  return e;
}

// MSVC: define dso_local void @"?ret_private_hfa@@YA?AUPrivateHFA@@XZ"(ptr {{.*}}inreg {{.*}}sret(%struct.PrivateHFA)
PrivateHFA ret_private_hfa() {
  PrivateHFA p{};
  return p;
}

// Non-empty bases keep HFA eligibility, while empty base classes disqualify
// HFA classification on Windows MSVC IA-64 (passed in GR slots instead of FR).
struct EmptyBaseD : EmptyBase { double a, b; };
struct BaseThenEmptyD : BaseD, EmptyBase { double b; };
struct NestedEmptyBase : EmptyBase {};
struct IndirectEmptyBaseD : NestedEmptyBase { double a, b; };

// MSVC: define dso_local {{(noundef )?}}double @arg_empty_base_d([2 x i64] %e.coerce)
// LINUX: define dso_local {{(noundef )?}}double @arg_empty_base_d([2 x double] %e.coerce)
extern "C" double arg_empty_base_d(EmptyBaseD e) { return e.a + e.b; }

// MSVC: define dso_local {{(noundef )?}}double @arg_base_then_empty_d([2 x i64] %e.coerce)
// LINUX: define dso_local {{(noundef )?}}double @arg_base_then_empty_d([2 x double] %e.coerce)
extern "C" double arg_base_then_empty_d(BaseThenEmptyD e) { return e.a + e.b; }

// MSVC: define dso_local {{(noundef )?}}double @arg_indirect_empty_base_d([2 x i64] %e.coerce)
// LINUX: define dso_local {{(noundef )?}}double @arg_indirect_empty_base_d([2 x double] %e.coerce)
extern "C" double arg_indirect_empty_base_d(IndirectEmptyBaseD e) { return e.a + e.b; }

// C++ instance methods returning any aggregate pass this in r32 and inreg sret in r33.
// MSVC: define dso_local void @"?m_s4@Widget@@QEAA?AUS4@@H@Z"(ptr {{.*}}%this, ptr {{.*}}inreg {{.*}}sret(%struct.S4)
S4 Widget::m_s4(int x) { return {base + x}; }

// MSVC: define dso_local void @"?m_hfa4@Widget@@QEAA?AUHFA4f@@M@Z"(ptr {{.*}}%this, ptr {{.*}}inreg {{.*}}sret(%struct.HFA4f)
HFA4f Widget::m_hfa4(float x) { return {(float)base, x, 1.0f, 2.0f}; }

// MSVC: define dso_local void @"?m_s40@Widget@@QEAA?AUS40@@H@Z"(ptr {{.*}}%this, ptr {{.*}}inreg {{.*}}sret(%struct.S40)
S40 Widget::m_s40(int x) {
  S40 r = {{base, x, 0, 0, 0}};
  return r;
}
