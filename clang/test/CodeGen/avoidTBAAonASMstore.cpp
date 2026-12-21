// REQUIRES: x86-registered-target
// RUN: %clang_cc1 -triple i386-unknown-linux-gnu -O2 -disable-llvm-passes -fasm-blocks %s -emit-llvm -o - | FileCheck --check-prefix=STORE-LINE %s
// Use an integer return type (64-bit EAX:EDX) to verify the implicit MS inline
// asm return store does not carry TBAA metadata; x87 floating-point returns no
// longer emit an EAX:EDX return store on every asm block.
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
