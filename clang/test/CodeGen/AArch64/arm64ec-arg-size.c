// RUN: %clang_cc1 -triple arm64ec-pc-windows-msvc -emit-llvm -o - %s | FileCheck %s --check-prefix=EC
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM64

typedef struct { char b[9]; } S9;
typedef struct { int a, b, c; } S12;
typedef struct { char b[15]; } S15;
typedef struct { long long a, b; } S16;

// EC: define dso_local "arm64ec-arg-size"="9" [2 x i64] @f9([2 x i64] "arm64ec-arg-size"="9" %x.coerce)
// ARM64: define dso_local [2 x i64] @f9([2 x i64] %x.coerce)
S9 f9(S9 x) { return x; }

// EC: define dso_local "arm64ec-arg-size"="12" [2 x i64] @f12([2 x i64] "arm64ec-arg-size"="12" %x.coerce)
// ARM64: define dso_local [2 x i64] @f12([2 x i64] %x.coerce)
S12 f12(S12 x) { return x; }

// EC: define dso_local "arm64ec-arg-size"="15" [2 x i64] @f15([2 x i64] "arm64ec-arg-size"="15" %x.coerce)
// ARM64: define dso_local [2 x i64] @f15([2 x i64] %x.coerce)
S15 f15(S15 x) { return x; }

// 16-byte struct matches coerced size; no arm64ec-arg-size attribute needed.
// EC: define dso_local [2 x i64] @f16([2 x i64] %x.coerce)
// ARM64: define dso_local [2 x i64] @f16([2 x i64] %x.coerce)
S16 f16(S16 x) { return x; }
