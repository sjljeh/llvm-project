// RUN: %clang_cc1 -triple alpha64-pc-windows-msvc -fms-compatibility -E -dM -x c /dev/null | FileCheck %s
// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -fms-compatibility -E -dM -x c /dev/null | FileCheck %s --check-prefix=ALPHA32

// CHECK: #define _M_ALPHA 1
// CHECK: #define _M_ALPHA64 1
// CHECK: #define _WIN32 1
// CHECK: #define _WIN64 1
// CHECK: #define __SIZEOF_POINTER__ 8
// CHECK: #define __alpha 1
// CHECK: #define __alpha__ 1
// CHECK-NOT: #define _ILP32

// ALPHA32: #define _ALPHA_ 1
// ALPHA32: #define _ILP32 1
// ALPHA32: #define _M_ALPHA 1
// ALPHA32-NOT: #define _M_ALPHA64
// ALPHA32: #define _WIN32 1
// ALPHA32-NOT: #define _WIN64
// ALPHA32: #define __SIZEOF_POINTER__ 4
// ALPHA32: #define __alpha 1
// ALPHA32: #define __alpha__ 1
