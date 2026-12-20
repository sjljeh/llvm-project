// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility -O2 -emit-llvm %s -o - | FileCheck %s

typedef union __declspec(intrin_type) __declspec(align(8)) __n64 {
  unsigned __int64 n64_u64[1];
  double n64_f64[1];
} __n64;

typedef union __declspec(intrin_type) __declspec(align(16)) __n128 {
  unsigned __int64 n128_u64[2];
  double n128_f64[2];
} __n128;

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

// CHECK-LABEL: define dso_local <1 x i64> @pass_n64(<1 x i64> {{.*}}, <1 x i64> {{.*}})
__n64 pass_n64(__n64 a, __n64 b) { return b; }

// CHECK-LABEL: define dso_local <2 x i64> @pass_n128(<2 x i64> {{.*}}, <2 x i64> {{.*}})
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
