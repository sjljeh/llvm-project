// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -O2 -S -o - %s | FileCheck %s --check-prefix=A32
// RUN: %clang_cc1 -triple alpha64-pc-windows-msvc -O2 -S -o - %s | FileCheck %s --check-prefix=A64
// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -O2 -emit-obj -o /dev/null %s
// RUN: %clang_cc1 -triple alpha64-pc-windows-msvc -O2 -emit-obj -o /dev/null %s

struct Single {
  int a;
  virtual int g(int x) { return a + x; }
};

struct Base1 {
  int x;
  virtual int f1(int a) { return x + a; }
};

struct Base2 {
  int y;
  virtual int f2(int a, double b) { return y + a + (int)b; }
};

struct Multi : Base1, Base2 {
  int z;
  int f2(int a, double b) override { return z + a + (int)b; }
};

struct VBase {
  int v;
  virtual int vf(int a) { return v + a; }
};

struct VDer : virtual VBase {
  int w;
  int vf(int a) override { return w + a; }
};

int (Single::*pmf_single())(int) { return &Single::g; }
int (Multi::*pmf_multi())(int, double) { return &Multi::f2; }
int (VDer::*pmf_virt())(int) { return &VDer::vf; }

// A32-LABEL: "??_9Single@@$BA@AA":
// A32:       ldl $[[VT:[0-9]+]],0($16)
// A32-NEXT:  ldl $27,0($[[VT]])
// A32-NEXT:  jmp $31,($27),0
// A32-LABEL: "??_9Multi@@$BA@AA":
// A32:       ldl $[[VT:[0-9]+]],0($16)
// A32-NEXT:  ldl $27,0($[[VT]])
// A32-NEXT:  jmp $31,($27),0
// A32-LABEL: "??_9VDer@@$BA@AA":
// A32:       ldl $[[VT:[0-9]+]],0($16)
// A32-NEXT:  ldl $27,0($[[VT]])
// A32-NEXT:  jmp $31,($27),0

// A64-LABEL: "??_9Single@@$BA@AA":
// A64:       ldq $[[VT:[0-9]+]],0($16)
// A64-NEXT:  ldq $27,0($[[VT]])
// A64-NEXT:  jmp $31,($27),0
// A64-LABEL: "??_9Multi@@$BA@AA":
// A64:       ldq $[[VT:[0-9]+]],0($16)
// A64-NEXT:  ldq $27,0($[[VT]])
// A64-NEXT:  jmp $31,($27),0
// A64-LABEL: "??_9VDer@@$BA@AA":
// A64:       ldq $[[VT:[0-9]+]],0($16)
// A64-NEXT:  ldq $27,0($[[VT]])
// A64-NEXT:  jmp $31,($27),0
