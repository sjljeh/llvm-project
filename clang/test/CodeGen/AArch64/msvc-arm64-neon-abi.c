// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility -O2 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility -O2 -emit-llvm -x c++ %s -o - | FileCheck %s --check-prefix=CXX
// RUN: %clang_cc1 -triple aarch64-w64-windows-gnu -fms-extensions -fms-compatibility -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=MINGW

#ifdef __cplusplus
extern "C" {
#endif

typedef union __declspec(intrin_type) __n8 {
  unsigned __int8 n8_u8[1];
} __n8;

typedef union __declspec(intrin_type) __declspec(align(2)) __n16 {
  unsigned __int16 n16_u16[1];
} __n16;

typedef union __declspec(intrin_type) __declspec(align(4)) __n32 {
  unsigned __int32 n32_u32[1];
  float n32_f32[1];
} __n32;

typedef union __declspec(intrin_type) __declspec(align(8)) __n64 {
  unsigned __int64 n64_u64[1];
  double n64_f64[1];
} __n64;

typedef union __declspec(intrin_type) __declspec(align(16)) __n128 {
  unsigned __int64 n128_u64[2];
  double n128_f64[2];
} __n128;

typedef struct __n32x2 { __n32 a; __n32 b; } __n32x2;
typedef struct __n32_and_float { __n32 a; float b; } __n32_and_float;
typedef struct __n64x2 { __n64 val[2]; } __n64x2;
typedef struct __n128x2 { __n128 val[2]; } __n128x2;
typedef struct __n128x4 { __n128 val[4]; } __n128x4;
typedef struct __n128x5 { __n128 val[5]; } __n128x5;

typedef union __declspec(align(16)) PlainUnion128 {
  unsigned __int64 u64[2];
} PlainUnion128;

typedef struct __declspec(intrin_type) __declspec(align(16)) IntrinStruct128 {
  unsigned __int64 u64[2];
} IntrinStruct128;

// CHECK-LABEL: define dso_local <1 x i8> @pass_n8(<1 x i8> {{.*}}, <1 x i8> {{.*}})
// MINGW-LABEL: define dso_local i8 @pass_n8(i8 {{.*}}, i8 {{.*}})
__n8 pass_n8(__n8 a, __n8 b) { return b; }

// CHECK-LABEL: define dso_local half @pass_n16(half {{.*}}, half {{.*}})
__n16 pass_n16(__n16 a, __n16 b) { return b; }

// CHECK-LABEL: define dso_local float @pass_n32(float {{.*}}, float {{.*}})
__n32 pass_n32(__n32 a, __n32 b) { return b; }

// CHECK-LABEL: define dso_local [2 x float] @pass_n32x2([2 x float] {{.*}}, [2 x float] {{.*}})
__n32x2 pass_n32x2(__n32x2 a, __n32x2 b) { return b; }

// __n32 and scalar float must NOT combine into a single HFA (MSVC passes in GPR i64).
// CHECK-LABEL: define dso_local i64 @pass_n32_and_float(i64 {{.*}}, i64 {{.*}})
__n32_and_float pass_n32_and_float(__n32_and_float a, __n32_and_float b) { return b; }

// CHECK-LABEL: define dso_local <1 x i64> @pass_n64(<1 x i64> {{.*}}, <1 x i64> {{.*}})
// MINGW-LABEL: define dso_local i64 @pass_n64(i64 {{.*}}, i64 {{.*}})
__n64 pass_n64(__n64 a, __n64 b) { return b; }

// CHECK-LABEL: define dso_local <2 x i64> @pass_n128(<2 x i64> {{.*}}, <2 x i64> {{.*}})
// MINGW-LABEL: define dso_local i128 @pass_n128(i128 {{.*}}, i128 {{.*}})
__n128 pass_n128(__n128 a, __n128 b) { return b; }

// CHECK-LABEL: define dso_local [2 x <1 x i64>] @pass_n64x2([2 x <1 x i64>] {{.*}}, [2 x <1 x i64>] {{.*}})
__n64x2 pass_n64x2(__n64x2 a, __n64x2 b) { return b; }

// CHECK-LABEL: define dso_local [2 x <2 x i64>] @pass_n128x2([2 x <2 x i64>] {{.*}}, [2 x <2 x i64>] {{.*}})
__n128x2 pass_n128x2(__n128x2 a, __n128x2 b) { return b; }

// CHECK-LABEL: define dso_local [4 x <2 x i64>] @pass_n128x4([4 x <2 x i64>] {{.*}}, [4 x <2 x i64>] {{.*}})
__n128x4 pass_n128x4(__n128x4 a, __n128x4 b) { return b; }

// CHECK-LABEL: define dso_local void @pass_n128x5(ptr {{.*}} sret(%struct.__n128x5) {{.*}}, ptr {{.*}}, ptr {{.*}})
__n128x5 pass_n128x5(__n128x5 a, __n128x5 b) { return b; }

// CHECK-LABEL: define dso_local i128 @pass_plain128(i128 {{.*}}, i128 {{.*}})
PlainUnion128 pass_plain128(PlainUnion128 a, PlainUnion128 b) { return b; }

// CHECK-LABEL: define dso_local i128 @pass_struct128(i128 {{.*}}, i128 {{.*}})
IntrinStruct128 pass_struct128(IntrinStruct128 a, IntrinStruct128 b) { return b; }

#ifdef __cplusplus
}

// A C++ union with a user-defined constructor is NOT an HVA even with intrin_type.
union __declspec(intrin_type) __declspec(align(8)) NonTrivCtor {
  unsigned __int64 u;
  NonTrivCtor() : u(42) {}
};

// CXX-LABEL: define dso_local void @"?pass_nontriv@@YA?ATNonTrivCtor@@T1@0@Z"(ptr {{.*}} sret(%union.NonTrivCtor) {{.*}}, i64 {{.*}}, i64 {{.*}})
NonTrivCtor pass_nontriv(NonTrivCtor a, NonTrivCtor b) { return b; }
#endif
