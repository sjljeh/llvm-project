// REQUIRES: mips-registered-target
// Verify Windows NT MIPS vcall thunks (??_9) compile cleanly for single,
// multiple, and virtual inheritance without clobbering argument registers or
// the stack pointer.
// RUN: %clang_cc1 -triple mipsel-pc-windows-msvc -O2 -S %s -o - | FileCheck %s

struct Single {
  int x;
  virtual int f0();
  virtual int f6(int a, int b, int c, int d, int e, int f);
};

struct Base1 { int b1; virtual int g1(int a); };
struct Base2 { int b2; virtual int g2(int a, int b, int c, int d, int e); };
struct Multi : Base1, Base2 {
  int m;
  int g1(int a) override;
  int g2(int a, int b, int c, int d, int e) override;
};

struct VBase { int vb; virtual int hv(int a); };
struct VMid1 : virtual VBase { int m1; };
struct VMid2 : virtual VBase { int m2; };
struct Diamond : VMid1, VMid2 {
  int d;
  int hv(int a) override;
};

using SingleF0 = int (Single::*)();
using SingleF6 = int (Single::*)(int, int, int, int, int, int);
using MultiG2 = int (Multi::*)(int, int, int, int, int);
using DiamondHv = int (Diamond::*)(int);

SingleF0 get_s0() { return &Single::f0; }
SingleF6 get_s6() { return &Single::f6; }
MultiG2 get_m2() { return &Multi::g2; }
DiamondHv get_dh() { return &Diamond::hv; }

// CHECK-LABEL: "??_9Single@@$BA@AA":
// CHECK:       .frame $sp,0,$ra
// CHECK:       lw $[[VT:[0-9]+]], 0($4)
// CHECK-NEXT:  lw $25, 0($[[VT]])
// CHECK-NEXT:  jr $25

// CHECK-LABEL: "??_9Single@@$B3AA":
// CHECK:       .frame $sp,0,$ra
// CHECK:       lw $[[VT2:[0-9]+]], 0($4)
// CHECK-NEXT:  lw $25, 4($[[VT2]])
// CHECK-NEXT:  jr $25

// CHECK-LABEL: "??_9Multi@@$BA@AA":
// CHECK:       .frame $sp,0,$ra
// CHECK:       lw $[[VT3:[0-9]+]], 0($4)
// CHECK-NEXT:  lw $25, 0($[[VT3]])
// CHECK-NEXT:  jr $25

// CHECK-LABEL: "??_9Diamond@@$BA@AA":
// CHECK:       .frame $sp,0,$ra
// CHECK:       lw $[[VT4:[0-9]+]], 0($4)
// CHECK-NEXT:  lw $25, 0($[[VT4]])
// CHECK-NEXT:  jr $25
