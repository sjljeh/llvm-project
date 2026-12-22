// REQUIRES: x86-registered-target
// Verify MSVC widening pointer-to-integer static initializers on 32-bit targets
// (e.g. i386 KdDebuggerDataBlock casting 32-bit pointers to ULONG64):
// - Accepted in C and C++ static initializers and lowered to packed
//   <{ i32 ptrtoint (ptr @sym to i32), [4 x i8] zeroinitializer }> with
//   IMAGE_REL_I386_DIR32 at offset +0.
// - Narrowing casts, _BitInt widening casts, and C++ constexpr still produce errors.

// RUN: %clang_cl --target=i386-pc-windows-msvc /TC /W3 /WX /clang:-S /clang:-emit-llvm /clang:-o /clang:- -- %s | FileCheck %s
// RUN: %clang_cl --target=i386-pc-windows-msvc /TC /W3 /WX -Xclang -fexperimental-new-constant-interpreter /clang:-S /clang:-emit-llvm /clang:-o /clang:- -- %s | FileCheck %s
// RUN: %clang_cl --target=i386-pc-windows-msvc /TC /W3 /WX /O2 /c /Fo%t.obj -- %s
// RUN: %clang_cl --target=i386-pc-windows-msvc /TP /W3 /WX /O2 /c /Fo%t.cpp.obj -- %s
// RUN: not %clang_cl --target=i386-pc-windows-msvc /TC /W3 /DNEG_NARROW /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-NARROW %s
// RUN: not %clang_cl --target=i386-pc-windows-msvc /TC /W3 /DNEG_BITINT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-BITINT %s
// RUN: not %clang_cl --target=i386-pc-windows-msvc /TC /W3 -Xclang -fexperimental-new-constant-interpreter /DNEG_BITINT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-BITINT %s
// RUN: not %clang_cl --target=i386-pc-windows-msvc /TP /W3 /DNEG_CONSTEXPR /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-CONSTEXPR %s

// CHECK: @Table = dso_local global [4 x <{ i32, [4 x i8] }>] [
// CHECK-SAME: <{ i32, [4 x i8] }> <{ i32 ptrtoint (ptr @fn to i32), [4 x i8] zeroinitializer }>,
// CHECK-SAME: <{ i32, [4 x i8] }> <{ i32 ptrtoint (ptr @g to i32), [4 x i8] zeroinitializer }>,
// CHECK-SAME: <{ i32, [4 x i8] }> <{ i32 ptrtoint (ptr getelementptr (i8, ptr @g, i64 4) to i32), [4 x i8] zeroinitializer }>,
// CHECK-SAME: <{ i32, [4 x i8] }> <{ i32 ptrtoint (ptr getelementptr (i8, ptr @g, i64 8) to i32), [4 x i8] zeroinitializer }>
// CHECK-SAME: ], align 8
// CHECK: @MixedTable = dso_local global <{ i64, <{ i32, [4 x i8] }>, i64 }> <{ i64 0, <{ i32, [4 x i8] }> <{ i32 ptrtoint (ptr @g to i32), [4 x i8] zeroinitializer }>, i64 42 }>, align 8
// CHECK: @StructInit = dso_local global { i32, [4 x i8], <{ i32, [4 x i8] }>, <{ i32, [4 x i8] }>, i32, [4 x i8] }
// CHECK-SAME: i32 287454020, [4 x i8] zeroinitializer,
// CHECK-SAME: <{ i32, [4 x i8] }> <{ i32 ptrtoint (ptr @fn to i32), [4 x i8] zeroinitializer }>,
// CHECK-SAME: <{ i32, [4 x i8] }> <{ i32 ptrtoint (ptr @g to i32), [4 x i8] zeroinitializer }>,
// CHECK-SAME: i32 1432778632, [4 x i8] zeroinitializer
// CHECK-SAME: align 8
// CHECK: define dso_local i64 @runtime_cast()
// CHECK: ret i64 ptrtoint (ptr @g to i64)

// ERR-NARROW: initializer element is not a compile-time constant
// ERR-BITINT: initializer element is not a compile-time constant
// ERR-CONSTEXPR: constexpr variable 'cx' must be initialized by a constant expression

typedef unsigned long long ULONG64;
typedef unsigned long ULONG_PTR;
typedef long LONG_PTR;

#ifdef __cplusplus
extern "C" {
#endif
void fn(void);
extern int g;
#ifdef __cplusplus
}
#endif

ULONG64 Table[] = {
    (ULONG64)(fn),
    (ULONG64)(&g),
    (ULONG64)((char *)&g + 4),
    (ULONG64)(&g) + 8,
};

ULONG64 MixedTable[] = {
    0,
    (ULONG64)(ULONG_PTR)(&g),
    42,
};

long long SignedTable[] = {
    (long long)(fn),
    (long long)(LONG_PTR)(&g),
};

struct DataBlock {
  int tag;
  ULONG64 a;
  ULONG64 b;
  int end;
};

struct DataBlock StructInit = {
    0x11223344,
    (ULONG64)(fn),
    (ULONG64)(&g),
    0x55667788,
};

// Also ensure runtime rvalue casts in functions continue to emit normal i64.
ULONG64 runtime_cast(void) {
  return (ULONG64)(&g);
}

#ifdef NEG_NARROW
unsigned short bad_narrow = (unsigned short)(&g);
#endif

#ifdef NEG_BITINT
unsigned _BitInt(129) bad_bitint = (unsigned _BitInt(129))(&g);
#endif

#ifdef NEG_CONSTEXPR
constexpr ULONG64 cx = (ULONG64)(&g);
#endif
