// REQUIRES: x86-registered-target
// RUN: %clang_cc1 -triple i386-unknown-linux-gnu -O2 -disable-llvm-passes -fasm-blocks %s -emit-llvm -o - | FileCheck --check-prefix=STORE-LINE %s
// Verify that implicit MS inline asm return stores do not carry TBAA metadata
// across integer (EAX:EDX), x87 (st(0)), and vectorcall (XMM0) returns.
long long foo(long long z) {
  // STORE-LINE-LABEL: define{{.*}} i64 @_Z3foox
  unsigned short ControlWord;
  __asm { fnstcw word ptr[ControlWord]}
  ;
  // STORE-LINE: call i64 asm sideeffect inteldialect
  // STORE-LINE-NEXT: store i64 %{{.*}}, ptr %{{.*}},
  // STORE-LINE-NOT: align 4, !tbaa
  // STORE-LINE-SAME: align 4
  return z;
}

double foo_x87(double z) {
  // STORE-LINE-LABEL: define{{.*}} double @_Z7foo_x87d
  __asm { fld qword ptr [z] }
  // STORE-LINE: call double asm sideeffect "", "={st}"()
  // STORE-LINE-NEXT: ret double
}

float __vectorcall foo_xmm0(float z) {
  // STORE-LINE-LABEL: define{{.*}} x86_vectorcallcc noundef float @_Z8foo_xmm0f
  __asm { addss xmm0, xmm0 }
  // STORE-LINE: call float asm sideeffect inteldialect "addss xmm0, xmm0", "=&{xmm0},
  // STORE-LINE-NEXT: ret float
}

float __vectorcall foo_xmm0_explicit(float z) {
  // STORE-LINE-LABEL: define{{.*}} x86_vectorcallcc noundef float @_Z17foo_xmm0_explicitf
  __asm { addss xmm0, xmm0 }
  // STORE-LINE: call float asm sideeffect inteldialect "addss xmm0, xmm0", "=&{xmm0},
  // STORE-LINE-NEXT: store float %{{.*}}, ptr %retval,
  // STORE-LINE-NOT: align 4, !tbaa
  // STORE-LINE-SAME: align 4
  if (z > 0.0f)
    return z;
}
