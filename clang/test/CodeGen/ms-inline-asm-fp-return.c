// REQUIRES: x86-registered-target
// RUN: %clang_cc1 %s -triple i386-pc-windows-msvc -fms-extensions -fasm-blocks -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple i386-pc-windows-msvc -target-feature +sse2 -fms-extensions -fasm-blocks -O0 -mllvm -verify-machineinstrs -S -o - | FileCheck %s --check-prefix=ASM-O0
// RUN: %clang_cc1 %s -triple i386-pc-windows-msvc -target-feature +sse2 -fms-extensions -fasm-blocks -O2 -mllvm -verify-machineinstrs -S -o - | FileCheck %s --check-prefix=ASM-O2
// RUN: %clang_cc1 %s -triple i386-unknown-linux-gnu -fms-extensions -fasm-blocks -DLINUX_LD -emit-llvm -o - | FileCheck %s --check-prefix=LINUX

// Verify that x86-32 functions returning floating-point types with MS inline
// asm do not clobber st(0) by reading EAX / EAX:EDX, and only read st(0) on
// fallthrough from an asm-reachable path (never on explicit returns, naked
// functions, or non-asm fallthroughs).

// CHECK-LABEL: define dso_local float @ret_float(float noundef %x)
// CHECK:       call void asm sideeffect inteldialect "fld dword ptr $0\0A\09fadd st(0), st(0)", "*m,~{dirflag},~{fpsr},~{flags}"
// CHECK:       %[[ST:.*]] = call float asm sideeffect "", "={st}"()
// CHECK-NEXT:  ret float %[[ST]]
float ret_float(float x) {
  __asm {
    fld x
    fadd st(0), st(0)
  }
}

// CHECK-LABEL: define dso_local double @ret_double_ldexp(double noundef %value, i32 noundef %exp)
// CHECK:       call void asm sideeffect inteldialect "fild dword ptr $0\0A\09fld qword ptr $1\0A\09fscale\0A\09fstp st(1)", "*m,*m,~{dirflag},~{fpsr},~{flags}"
// CHECK:       %[[ST:.*]] = call double asm sideeffect "", "={st}"()
// CHECK-NEXT:  ret double %[[ST]]
double ret_double_ldexp(double value, int exp) {
  __asm {
    fild exp
    fld value
    fscale
    fstp st(1)
  }
}

// CHECK-LABEL: define dso_local double @explicit_return_logb(double noundef %x)
// CHECK:       call void asm sideeffect inteldialect
// CHECK-NOT:   ={st}
// CHECK-NOT:   =A
// CHECK:       ret double
double explicit_return_logb(double x) {
  double val;
  __asm fld [x]
  __asm fxtract
  __asm fstp st(0)
  __asm fstp [val]
  return val;
}

// CHECK-LABEL: define dso_local double @split_asm_blocks(double noundef %x)
// CHECK:       call void asm sideeffect inteldialect "fld qword ptr $0"
// CHECK-NOT:   ={st}
// CHECK:       call void asm sideeffect inteldialect "fadd st(0), st(0)"
// CHECK:       %[[ST:.*]] = call double asm sideeffect "", "={st}"()
// CHECK-NEXT:  ret double %[[ST]]
double split_asm_blocks(double x) {
  __asm { fld x }
  __asm { fadd st(0), st(0) }
}

// CHECK-LABEL: define dso_local double @cond_return_and_asm(double noundef %x, i32 noundef %c)
// CHECK:       if.then:
// CHECK:       store double %{{.*}}, ptr %retval
// CHECK:       if.end:
// CHECK:       call void asm sideeffect inteldialect "fld qword ptr $0\0A\09fadd st(0), st(0)"
// CHECK:       %[[ST:.*]] = call double asm sideeffect "", "={st}"()
// CHECK:       store double %[[ST]], ptr %retval
// CHECK:       ret double
double cond_return_and_asm(double x, int c) {
  if (c)
    return x * 3.0;
  __asm {
    fld x
    fadd st(0), st(0)
  }
}

// CHECK-LABEL: define dso_local x86_vectorcallcc float @"\01ret_vectorcall@@4"(float inreg noundef %x)
// CHECK:       %[[XMM:.*]] = call float asm sideeffect inteldialect "addss xmm0, xmm0", "=&{xmm0},~{dirflag},~{fpsr},~{flags}"()
// CHECK-NOT:   ~{xmm0}
// CHECK-NOT:   ={st}
// CHECK:       ret float %[[XMM]]
float __vectorcall ret_vectorcall(float x) {
  __asm { addss xmm0, xmm0 }
}

// Verify static __vectorcall with implicit XMM0 input is not killed by DAE or
// inlined away from its ABI boundary at -O2.
static float __vectorcall static_ret_vc(float x) {
  __asm { addss xmm0, xmm0 }
}

// ASM-O2-LABEL: _call_static_ret_vc:
// ASM-O2:       movss
// ASM-O2:       calll static_ret_vc@@4
float call_static_ret_vc(float v) {
  return static_ret_vc(v);
}

// Naked functions must not emit implicit st(0) capture or stack stores.
// CHECK-LABEL: define dso_local double @naked_sin(double noundef %0)
// CHECK:       call void asm sideeffect inteldialect "fld qword ptr [esp + $$4]\0A\09fsin\0A\09ret"
// CHECK-NOT:   ={st}
// CHECK:       unreachable
// ASM-O0-LABEL: _naked_sin:
// ASM-O0:       fldl 4(%esp)
// ASM-O0-NEXT:  fsin
// ASM-O0-NEXT:  retl
// ASM-O0-NOT:   fstpl
__declspec(naked) double naked_sin(double x) {
  __asm {
    fld qword ptr [esp+4]
    fsin
    ret
  }
}

// Non-asm fallthrough path must not emit spurious st(0) capture.
// CHECK-LABEL: define dso_local double @non_asm_fallthrough(double noundef %x, i32 noundef %c)
// CHECK:       if.then:
// CHECK:       call void asm sideeffect inteldialect "nop"
// CHECK:       if.end:
// CHECK-NOT:   ={st}
// CHECK:       ret double
double non_asm_fallthrough(double x, int c) {
  if (c) {
    __asm { nop }
    return x;
  }
}

#ifdef LINUX_LD
// 80-bit long double under __regcall/__vectorcall still returns in x87 st(0).
// LINUX-LABEL: define dso_local x86_regcallcc x86_fp80 @__regcall3__regcall_ld(x86_fp80 noundef %x)
// LINUX-NOT:   =A
// LINUX:       %[[ST:.*]] = call x86_fp80 asm sideeffect "", "={st}"()
// LINUX-NEXT:  ret x86_fp80 %[[ST]]
long double __regcall regcall_ld(long double x) {
  __asm {
    fld tbyte ptr [x]
    fadd st(0), st(0)
  }
}
#endif
