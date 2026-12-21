// REQUIRES: x86-registered-target
// RUN: %clang_cc1 %s -triple i386-pc-windows-msvc -fasm-blocks -emit-llvm -o - | FileCheck %s

// Verify that x86-32 functions returning floating-point types with MS inline
// asm do not clobber st(0) by reading EAX / EAX:EDX, and only read st(0) on
// fallthrough (never on functions with explicit return statements).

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
// CHECK-NEXT:  store double %[[ST]], ptr %retval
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
// CHECK:       %[[XMM:.*]] = call float asm sideeffect inteldialect "addss xmm0, xmm0", "={xmm0},~{xmm0},~{dirflag},~{fpsr},~{flags}"()
// CHECK-NOT:   ={st}
// CHECK:       ret float %[[XMM]]
float __vectorcall ret_vectorcall(float x) {
  __asm { addss xmm0, xmm0 }
}
