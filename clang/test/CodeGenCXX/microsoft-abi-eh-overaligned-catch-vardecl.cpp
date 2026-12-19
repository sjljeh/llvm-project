// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=WIN64
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=WIN64
// RUN: %clang_cc1 -triple thumbv7-pc-windows-msvc -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM32

// MicrosoftCXXABI::emitBeginCatch must check
// getDeclAlign(CatchParam), not only getTypeAlignInChars(CatchType), so
// VarDecl-level aligned(32) catch parameters are NOT placed directly into
// unrealigned fixed catch slots on x64, ARM64, or ARM32. Also ensure the
// source copy alignment does not exceed CatchType's natural alignment (4).

struct S {
  int a[8];
};

void may_throw();
void use_s(S *);

void catch_vardecl_aligned() {
  try {
    may_throw();
  } catch (S __attribute__((aligned(32))) x) {
    use_s(&x);
  }
}

// WIN64-LABEL: define dso_local void @"?catch_vardecl_aligned@@YAXXZ"()
// WIN64: %x = alloca %struct.S, align 32
// WIN64: %catch.ptr = alloca ptr, align 8
// WIN64: catchpad within %{{.*}} [ptr @"??_R0?AUS@@@8", i32 11, ptr %catch.ptr]
// WIN64: %[[SRC:.*]] = load ptr, ptr %catch.ptr, align 8
// WIN64: call void @llvm.memcpy.p0.p0.i64(ptr align 32 %x, ptr align 4 %[[SRC]], i64 32, i1 false)

// ARM32-LABEL: define dso_local arm_aapcs_vfpcc void @"?catch_vardecl_aligned@@YAXXZ"()
// ARM32: %x = alloca %struct.S, align 32
// ARM32: %catch.ptr = alloca ptr, align 4
// ARM32: catchpad within %{{.*}} [ptr @"??_R0?AUS@@@8", i32 11, ptr %catch.ptr]
// ARM32: %[[SRC:.*]] = load ptr, ptr %catch.ptr, align 4
// ARM32: call void @llvm.memcpy.p0.p0.i32(ptr align 32 %x, ptr align 4 %[[SRC]], i32 32, i1 false)
