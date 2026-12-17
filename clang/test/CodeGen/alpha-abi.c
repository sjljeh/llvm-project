// RUN: %clang_cc1 -triple alpha64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
// RUN: %clang_cc1 -triple alpha64-pc-windows-msvc -E -dM < /dev/null \
// RUN:   | FileCheck %s --check-prefix=AXP64
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -target-cpu ev67 -E -dM < /dev/null \
// RUN:   | FileCheck %s --check-prefix=EV67

#ifdef _WIN32
#pragma comment(lib, "kernel32")
#pragma detect_mismatch("alpha_key", "alpha_val")
#endif

// AXP64: #define _M_ALPHA64 1
// AXP64-NOT: #define _ALPHA32_
// AXP64: #define __SIZEOF_POINTER__ 8

// EV67: #define __alpha_bwx__ 1
// EV67: #define __alpha_cix__ 1
// EV67: #define __alpha_fix__ 1
// EV67: #define __alpha_max__ 1

typedef struct {
  int a;
  int b;
} Small8;

typedef struct {
  long long a;
  long long b;
} Big16;

// CHECK-LABEL: define {{.*}}signext i32 @add_i32(i32 {{.*}}signext %a, i32 {{.*}}signext %b)
int add_i32(int a, unsigned int b) {
  return a + (int)b;
}

// CHECK-LABEL: define {{.*}}signext i32 @ret_u32(i32 {{.*}}signext %x)
unsigned int ret_u32(unsigned int x) {
  return x;
}

// WIN-LABEL: define {{.*}}i64 @ret_small8()
// ELF-LABEL: define {{.*}}void @ret_small8(ptr {{.*}}sret(%struct.Small8) align 4 %agg.result)
Small8 ret_small8(void) {
  Small8 s = {1, 2};
  return s;
}

// CHECK-LABEL: define {{.*}}void @ret_big16(ptr {{.*}}sret(%struct.Big16) align 8 %agg.result)
Big16 ret_big16(void) {
  Big16 b = {1, 2};
  return b;
}

// CHECK-LABEL: define {{.*}}{ double, double } @ret_complex_double()
_Complex double ret_complex_double(void) {
  return 1.0 + 2.0i;
}

// CHECK-LABEL: define {{.*}}void @pass_aggregates(i64 %s.coerce, [2 x i64] %b.coerce)
void pass_aggregates(Small8 s, Big16 b) {
  (void)s;
  (void)b;
}

// CHECK-LABEL: define {{.*}}double @inline_asm_regs(double noundef %x)
double inline_asm_regs(double x) {
  double y;
  long long r;
  __asm__("cpys %1, %1, %0" : "=f"(y) : "f"(x) : "$f1", "t0", "a0");
  __asm__("lda %0, %1($31)" : "=r"(r) : "K"(42) : "v0", "ra");
  return y + (double)r;
}

// WIN: !llvm.linker.options = !{![[LIB:[0-9]+]], ![[MM:[0-9]+]]}
// WIN: ![[LIB]] = !{!"/DEFAULTLIB:kernel32.lib"}
// WIN: ![[MM]] = !{!"/FAILIFMISMATCH:\22alpha_key=alpha_val\22"}
// ELF-NOT: !llvm.linker.options
