// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s --check-prefix=X64
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=X64-ABI23
// RUN: %clang_cc1 -triple i386-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s --check-prefix=X86

typedef float __attribute__((vector_size(16))) v4f32;

struct HFA4 { float a, b, c, d; };
struct HVA2 { v4f32 a, b; };
struct SmallInt { int x; };
struct HFA5 { float a, b, c, d, e; };
struct Empty {};
struct FloatBase { float a; };
struct EmptyBaseHFA : Empty { float a, b; };
struct NonEmptyBaseHFA : FloatBase { float b; };
struct CtorHFA {
  float a, b;
  CtorHFA(float x, float y) : a(x), b(y) {}
};
struct NuaEmptyHFA {
  [[msvc::no_unique_address]] Empty e;
  float a, b;
};

struct NonTrivialHFA {
  float a, b;
  ~NonTrivialHFA();
};

struct S {
  int base;
  HFA4 __vectorcall mem_hfa4(HFA4 v, int k);
  HVA2 __vectorcall mem_hva2(HVA2 v, int k);
  SmallInt __vectorcall mem_int(int k);
  HFA5 __vectorcall mem_hfa5();
  NonTrivialHFA __vectorcall mem_nt();
};

// Trivial HFA/HVA returned from __vectorcall C++ instance methods are returned
// directly in XMM0..XMM3 (no hidden sret pointer), matching MSVC.
HFA4 __vectorcall S::mem_hfa4(HFA4 v, int k) {
  v.a += static_cast<float>(base + k);
  return v;
}
// X64: define dso_local x86_vectorcallcc %struct.HFA4 @"?mem_hfa4@S@@{{[^"]*}}"(ptr {{[^,]*}} %this, %struct.HFA4 inreg %v.coerce, i32 noundef %k)
// X64-ABI23: define dso_local x86_vectorcallcc void @"?mem_hfa4@S@@{{[^"]*}}"(ptr {{[^,]*}} %this, ptr {{[^,]*}}sret(%struct.HFA4) {{[^,]*}} %agg.result, %struct.HFA4 inreg %v.coerce, i32 noundef %k)
// X86: define dso_local x86_vectorcallcc %struct.HFA4 @"?mem_hfa4@S@@{{[^"]*}}"(ptr inreg {{[^,]*}} %this, %struct.HFA4 inreg %v.coerce, i32 inreg noundef %k)

HVA2 __vectorcall S::mem_hva2(HVA2 v, int k) {
  return v;
}
// X64: define dso_local x86_vectorcallcc %struct.HVA2 @"?mem_hva2@S@@{{[^"]*}}"(ptr {{[^,]*}} %this, %struct.HVA2 inreg %v.coerce, i32 noundef %k)
// X86: define dso_local x86_vectorcallcc %struct.HVA2 @"?mem_hva2@S@@{{[^"]*}}"(ptr inreg {{[^,]*}} %this, %struct.HVA2 inreg %v.coerce, i32 inreg noundef %k)

// Non-HFA trivial structs and oversized HFAs (>4 elements) are returned
// indirectly via sret from C++ instance methods.
SmallInt __vectorcall S::mem_int(int k) {
  return {base + k};
}
// X64: define dso_local x86_vectorcallcc void @"?mem_int@S@@{{[^"]*}}"(ptr {{[^,]*}} %this, ptr {{[^,]*}}sret(%struct.SmallInt) {{[^,]*}} %agg.result, i32 noundef %k)
// X86: define dso_local x86_vectorcallcc void @"?mem_int@S@@{{[^"]*}}"(ptr inreg {{[^,]*}} %this, ptr {{[^,]*}}inreg {{[^,]*}}sret(%struct.SmallInt) {{[^,]*}} %agg.result, i32 noundef %k)

HFA5 __vectorcall S::mem_hfa5() {
  return {1, 2, 3, 4, 5};
}
// X64: define dso_local x86_vectorcallcc void @"?mem_hfa5@S@@{{[^"]*}}"(ptr {{[^,]*}} %this, ptr {{[^,]*}}sret(%struct.HFA5) {{[^,]*}} %agg.result)
// X86: define dso_local x86_vectorcallcc void @"?mem_hfa5@S@@{{[^"]*}}"(ptr inreg {{[^,]*}} %this, ptr {{[^,]*}}inreg {{[^,]*}}sret(%struct.HFA5) {{[^,]*}} %agg.result)

// Non-trivial destructor HFA: returned in XMM on x64, indirect sret on x86.
NonTrivialHFA __vectorcall S::mem_nt() {
  return {1, 2};
}
// X64: define dso_local x86_vectorcallcc %struct.NonTrivialHFA @"?mem_nt@S@@{{[^"]*}}"(ptr {{[^,]*}} %this)
// X86: define dso_local x86_vectorcallcc void @"?mem_nt@S@@{{[^"]*}}"(ptr inreg {{[^,]*}} %this, ptr {{[^,]*}}inreg {{[^,]*}}sret(%struct.NonTrivialHFA) {{[^,]*}} %agg.result)

// Empty bases and [[msvc::no_unique_address]] empty members disqualify HVA on
// both x64 and x86; non-empty float bases and user constructors remain HVAs.
EmptyBaseHFA __vectorcall free_eb(EmptyBaseHFA x) { return x; }
// X64: define dso_local x86_vectorcallcc void @"?free_eb@@{{[^"]*}}"(ptr {{[^,]*}}sret(%struct.EmptyBaseHFA) {{[^,]*}} %agg.result, i64 %x.coerce)
// X86: define dso_local x86_vectorcallcc void @"?free_eb@@{{[^"]*}}"(ptr {{[^,]*}}inreg {{[^,]*}}sret(%struct.EmptyBaseHFA) {{[^,]*}} %agg.result, ptr noundef byval(%struct.EmptyBaseHFA) align 4 %x)

NuaEmptyHFA __vectorcall free_nua(NuaEmptyHFA x) { return x; }
// X64: define dso_local x86_vectorcallcc i64 @"?free_nua@@{{[^"]*}}"(i64 %x.coerce)
// X86: define dso_local x86_vectorcallcc i64 @"?free_nua@@{{[^"]*}}"(ptr noundef byval(%struct.NuaEmptyHFA) align 4 %x)

NonEmptyBaseHFA __vectorcall free_noneb(NonEmptyBaseHFA x) { return x; }
// X64: define dso_local x86_vectorcallcc %struct.NonEmptyBaseHFA @"?free_noneb@@{{[^"]*}}"(%struct.NonEmptyBaseHFA inreg %x.coerce)
// X86: define dso_local x86_vectorcallcc %struct.NonEmptyBaseHFA @"?free_noneb@@{{[^"]*}}"(%struct.NonEmptyBaseHFA inreg %x.coerce)

CtorHFA __vectorcall free_ctor(CtorHFA x) { return x; }
// X64: define dso_local x86_vectorcallcc %struct.CtorHFA @"?free_ctor@@{{[^"]*}}"(%struct.CtorHFA inreg %x.coerce)
// X86: define dso_local x86_vectorcallcc %struct.CtorHFA @"?free_ctor@@{{[^"]*}}"(%struct.CtorHFA inreg %x.coerce)

struct NonTrivCopyF2 {
  float a, b;
  NonTrivCopyF2() = default;
  NonTrivCopyF2(const NonTrivCopyF2 &o) : a(o.a), b(o.b) {}
};

// On x64, records with non-trivial copy constructors are passed indirectly by
// pointer even under __vectorcall, while still returning in XMM0/XMM1.
NonTrivCopyF2 __vectorcall free_ntcopy(NonTrivCopyF2 x) { return x; }
// X64: define dso_local x86_vectorcallcc %struct.NonTrivCopyF2 @"?free_ntcopy@@{{[^"]*}}"(ptr {{[^,]*}} %x)
// X64-ABI23: define dso_local x86_vectorcallcc void @"?free_ntcopy@@{{[^"]*}}"(ptr {{[^,]*}}sret(%struct.NonTrivCopyF2) {{[^,]*}} %agg.result, %struct.NonTrivCopyF2 inreg %x.coerce)

struct SCopy {
  int tag;
  NonTrivCopyF2 __vectorcall mem_ntcopy(NonTrivCopyF2 in);
};
NonTrivCopyF2 __vectorcall SCopy::mem_ntcopy(NonTrivCopyF2 in) { return in; }
// X64: define dso_local x86_vectorcallcc %struct.NonTrivCopyF2 @"?mem_ntcopy@SCopy@@{{[^"]*}}"(ptr {{[^,]*}} %this, ptr {{[^,]*}} %in)

struct MoveOnlyDefault {
  v4f32 a, b;
  MoveOnlyDefault() = default;
  MoveOnlyDefault(MoveOnlyDefault &&) = default;
};

struct MoveOnlyHFA1 {
  double a;
  MoveOnlyHFA1() = default;
  MoveOnlyHFA1(MoveOnlyHFA1 &&) = default;
};

struct BothCopy {
  v4f32 a, b;
  BothCopy() = default;
  BothCopy(const BothCopy &) = default;
  BothCopy(BothCopy &o) : a(o.a), b(o.b) {}
};

struct TrivCopyUserMove {
  v4f32 a, b;
  TrivCopyUserMove() = default;
  TrivCopyUserMove(const TrivCopyUserMove &) = default;
  TrivCopyUserMove(TrivCopyUserMove &&o) : a(o.a), b(o.b) {}
};

// Move-only defaulted and mixed trivial+non-trivial copy records are passed
// indirectly on x64 and disqualified as HVA on x86-32; trivial-copy + user-move
// records remain direct HVAs on both x64 and x86-32.
MoveOnlyDefault __vectorcall free_mod(MoveOnlyDefault x) { return x; }
// X64: define dso_local x86_vectorcallcc %struct.MoveOnlyDefault @"?free_mod@@{{[^"]*}}"(ptr {{[^,]*}} %x)
// X64-ABI23: define dso_local x86_vectorcallcc void @"?free_mod@@{{[^"]*}}"(ptr {{[^,]*}}sret(%struct.MoveOnlyDefault) {{[^,]*}} %agg.result, %struct.MoveOnlyDefault inreg %x.coerce)
// X86: define dso_local x86_vectorcallcc void @"?free_mod@@{{[^"]*}}"(ptr {{[^,]*}}inreg {{[^,]*}}sret(%struct.MoveOnlyDefault) {{[^,]*}} %agg.result, ptr {{[^)]*}})

MoveOnlyHFA1 __vectorcall free_mohfa1(MoveOnlyHFA1 x) { return x; }
// X64: define dso_local x86_vectorcallcc %struct.MoveOnlyHFA1 @"?free_mohfa1@@{{[^"]*}}"(ptr {{[^,]*}} %x)
// X86: define dso_local x86_vectorcallcc void @"?free_mohfa1@@{{[^"]*}}"(ptr {{[^,]*}}inreg {{[^,]*}}sret(%struct.MoveOnlyHFA1) {{[^,]*}} %agg.result, ptr {{[^)]*}})

BothCopy __vectorcall free_bothcopy(BothCopy x) { return x; }
// X64: define dso_local x86_vectorcallcc %struct.BothCopy @"?free_bothcopy@@{{[^"]*}}"(ptr {{[^,]*}} %x)
// X86: define dso_local x86_vectorcallcc void @"?free_bothcopy@@{{[^"]*}}"(ptr {{[^,]*}}inreg {{[^,]*}}sret(%struct.BothCopy) {{[^,]*}} %agg.result, ptr {{[^)]*}})

TrivCopyUserMove __vectorcall free_tcum(TrivCopyUserMove x) { return x; }
// X64: define dso_local x86_vectorcallcc %struct.TrivCopyUserMove @"?free_tcum@@{{[^"]*}}"(%struct.TrivCopyUserMove inreg %x.coerce)
// X86: define dso_local x86_vectorcallcc %struct.TrivCopyUserMove @"?free_tcum@@{{[^"]*}}"(%struct.TrivCopyUserMove inreg %x.coerce)
