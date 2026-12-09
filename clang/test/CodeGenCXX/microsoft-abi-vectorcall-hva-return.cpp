// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s --check-prefix=X64
// RUN: %clang_cc1 -triple i386-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s --check-prefix=X86

typedef float __attribute__((vector_size(16))) v4f32;

struct HFA4 { float a, b, c, d; };
struct HVA2 { v4f32 a, b; };
struct SmallInt { int x; };
struct HFA5 { float a, b, c, d, e; };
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
// X86: define dso_local x86_vectorcallcc %struct.HFA4 @"?mem_hfa4@S@@{{[^"]*}}"(ptr inreg {{[^,]*}} %this, %struct.HFA4 inreg %v.coerce, i32 inreg noundef %k)

HVA2 __vectorcall S::mem_hva2(HVA2 v, int k) {
  return v;
}
// X64: define dso_local x86_vectorcallcc %struct.HVA2 @"?mem_hva2@S@@{{[^"]*}}"(ptr {{[^,]*}} %this, %struct.HVA2 inreg %v.coerce, i32 noundef %k)
// X86: define dso_local x86_vectorcallcc %struct.HVA2 @"?mem_hva2@S@@{{[^"]*}}"(ptr inreg {{[^,]*}} %this, %struct.HVA2 inreg %v.coerce, i32 inreg noundef %k)

// Non-HFA trivial structs, oversized HFAs (>4 elements), and non-trivial HFAs
// are still returned indirectly via sret from C++ instance methods.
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

NonTrivialHFA __vectorcall S::mem_nt() {
  return {1, 2};
}
// X64: define dso_local x86_vectorcallcc void @"?mem_nt@S@@{{[^"]*}}"(ptr {{[^,]*}} %this, ptr {{[^,]*}}sret(%struct.NonTrivialHFA) {{[^,]*}} %agg.result)
// X86: define dso_local x86_vectorcallcc void @"?mem_nt@S@@{{[^"]*}}"(ptr inreg {{[^,]*}} %this, ptr {{[^,]*}}inreg {{[^,]*}}sret(%struct.NonTrivialHFA) {{[^,]*}} %agg.result)
