// RUN: %clang_cc1 -triple thumbv7-windows-msvc -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple thumbv7-windows-msvc -fclang-abi-compat=23 -DABI23 -emit-llvm -o - %s | FileCheck --check-prefix=CHECK-ABI23 %s

struct A { int a; };
struct B { int b; };
struct MI : A, B { void f(); };
struct VI : virtual A { int c; void f(); };

typedef void (MI::*MIFnPtr)();
typedef int (VI::*VIDataPtr);

// Multi-slot member pointers on Windows ARM32 have 4-byte type alignment,
// unlike x86-32 (which uses 8-byte alignment for multi-slot member pointers).
static_assert(sizeof(MIFnPtr) == 8, "");
static_assert(sizeof(VIDataPtr) == 8, "");
#ifdef ABI23
static_assert(alignof(MIFnPtr) == 8, "");
static_assert(alignof(VIDataPtr) == 8, "");
#else
static_assert(alignof(MIFnPtr) == 4, "");
static_assert(alignof(VIDataPtr) == 4, "");
#endif

// Inside structs, MSVC aligns fields (and arrays) of multi-slot member
// pointers to 8 bytes.
struct WrapFn {
  char c;
  MIFnPtr p;
};
static_assert(__builtin_offsetof(WrapFn, p) == 8, "");
static_assert(sizeof(WrapFn) == 16, "");
static_assert(alignof(WrapFn) == 8, "");

struct WrapData {
  char c;
  VIDataPtr p;
};
static_assert(__builtin_offsetof(WrapData, p) == 8, "");
static_assert(sizeof(WrapData) == 16, "");
static_assert(alignof(WrapData) == 8, "");

struct WrapArr {
  char c;
  MIFnPtr arr[2];
};
static_assert(__builtin_offsetof(WrapArr, arr) == 8, "");
static_assert(sizeof(WrapArr) == 24, "");
static_assert(alignof(WrapArr) == 8, "");

// Parameter passing uses 4-byte alignment (2 x i32 rather than 8-byte aligned).
// CHECK-LABEL: define dso_local arm_aapcs_vfpcc void @"?take_memptr@@YAXHP8MI@@AAXXZ@Z"(i32 noundef %x, [2 x i32] %p.coerce)
// CHECK-ABI23-LABEL: define dso_local arm_aapcs_vfpcc void @"?take_memptr@@YAXHP8MI@@AAXXZ@Z"(i32 noundef %x, [1 x i64] %p.coerce)
void take_memptr(int x, MIFnPtr p) {}
