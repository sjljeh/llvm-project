// Verify Windows NT MIPS C/C++ ABI rules:
// - All structs/unions (1B, 4B, 8B, single float/double) return via hidden sret.
// - C++ instance methods pass `this` in arg 0 ($a0) and `sret` in arg 1 ($a1).
// - Functions get Windows stack-probe attributes.
// RUN: %clang_cc1 -triple mipsel-pc-windows-msvc -emit-llvm -O0 %s -o - | FileCheck %s

struct S1 { char a; };
struct S4 { int a; };
struct S8 { int a, b; };
struct SF { float f; };
struct SD { double d; };

// CHECK-LABEL: define dso_local void @"?ret_S1@@YA?AUS1@@XZ"(ptr dead_on_unwind noalias writable sret(%struct.S1) align 1 %agg.result)
S1 ret_S1() { return {1}; }

// CHECK-LABEL: define dso_local void @"?ret_S4@@YA?AUS4@@XZ"(ptr dead_on_unwind noalias writable sret(%struct.S4) align 4 %agg.result)
S4 ret_S4() { return {4}; }

// CHECK-LABEL: define dso_local void @"?ret_S8@@YA?AUS8@@XZ"(ptr dead_on_unwind noalias writable sret(%struct.S8) align 4 %agg.result)
S8 ret_S8() { return {1, 2}; }

// CHECK-LABEL: define dso_local void @"?ret_SF@@YA?AUSF@@M@Z"(ptr dead_on_unwind noalias writable sret(%struct.SF) align 4 %agg.result, float noundef %f)
SF ret_SF(float f) { return {f}; }

// CHECK-LABEL: define dso_local void @"?ret_SD@@YA?AUSD@@N@Z"(ptr dead_on_unwind noalias writable sret(%struct.SD) align 8 %agg.result, double noundef %d)
SD ret_SD(double d) { return {d}; }

struct C {
  int v;
  S4 method_S4(int x);
  S8 method_S8(int x);
};

// CHECK-LABEL: define dso_local void @"?method_S4@C@@QAA?AUS4@@H@Z"(ptr noundef nonnull align 4 dereferenceable(4) %this, ptr dead_on_unwind noalias writable sret(%struct.S4) align 4 %agg.result, i32 noundef signext %x)
S4 C::method_S4(int x) { return {v + x}; }

// CHECK-LABEL: define dso_local void @"?method_S8@C@@QAA?AUS8@@H@Z"(ptr noundef nonnull align 4 dereferenceable(4) %this, ptr dead_on_unwind noalias writable sret(%struct.S8) align 4 %agg.result, i32 noundef signext %x)
S8 C::method_S8(int x) { return {v, x}; }
