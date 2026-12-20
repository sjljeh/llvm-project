// RUN: %clang_cc1 -emit-llvm -o - -triple=i686-pc-windows-msvc -fcxx-exceptions -fexceptions -fms-extensions -Wno-jump-seh-finally %s | FileCheck %s --check-prefix=X86
// RUN: %clang_cc1 -emit-llvm -o - -triple=thumbv7-pc-windows-msvc -fcxx-exceptions -fexceptions -fms-extensions -Wno-jump-seh-finally %s | FileCheck %s --check-prefix=ARM

extern "C" void may_throw();

// EmitNoreturnRuntimeCallOrInvoke (call + invoke) and EmitRuntimeCallOrInvoke
// (ctor function-try-block implicit rethrow) must inherit x86_stdcallcc from
// @_CxxThrowException on 32-bit x86.

// X86-LABEL: define dso_local void @test_throw_call()
// X86: call x86_stdcallcc void @_CxxThrowException(ptr %{{.*}}, ptr @_TI1H)
// X86: declare dso_local x86_stdcallcc void @_CxxThrowException(ptr, ptr)
extern "C" void test_throw_call() {
  throw 42;
}

// X86-LABEL: define dso_local void @test_throw_invoke()
// X86: invoke x86_stdcallcc void @_CxxThrowException(ptr %{{.*}}, ptr @_TI1H)
// X86: invoke x86_stdcallcc void @_CxxThrowException(ptr null, ptr null)
extern "C" void test_throw_invoke() {
  try {
    try {
      throw 42;
    } catch (...) {
      throw;
    }
  } catch (...) {
  }
}

struct CtorTry {
  // X86-LABEL: define linkonce_odr dso_local x86_thiscallcc noundef ptr @"??0CtorTry@@QAE@XZ"
  // X86: call x86_stdcallcc void @_CxxThrowException(ptr null, ptr null)
  CtorTry() try {
    may_throw();
  } catch (...) {
  }
};

extern "C" void test_ctor_try() {
  CtorTry c;
}

// EmitRuntimeCallOrInvoke on an LLVM intrinsic must inherit CallingConv::C
// rather than stamping arm_aapcs_vfpcc onto @llvm.seh.localunwind.
// ARM-LABEL: define dso_local arm_aapcs_vfpcc void @test_arm_seh_localunwind(
// ARM: invoke void @llvm.seh.localunwind()
// ARM-NOT: arm_aapcs_vfpcc void @llvm.seh.localunwind
extern "C" void test_arm_seh_localunwind(int x) {
  __try {
    __try {
      may_throw();
    } __finally {
      if (x)
        goto out;
    }
  } __finally {
    may_throw();
  }
out:
  return;
}

// ARM-DAG: declare void @llvm.seh.localunwind()
