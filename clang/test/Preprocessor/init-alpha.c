// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -E -dM %s -o - | FileCheck %s --check-prefixes=CHECK,LDBL128,LINUX
// RUN: %clang_cc1 -triple alpha-unknown-netbsd -E -dM %s -o - | FileCheck %s --check-prefixes=CHECK,LDBL128,NETBSD
// RUN: %clang_cc1 -triple alpha-unknown-openbsd -E -dM %s -o - | FileCheck %s --check-prefixes=CHECK,LDBL64,OPENBSD

// CHECK: #define _IEEE_FP 1
// LINUX: #define _LONGLONG 1
// CHECK: #define _LP64 1
// CHECK: #define __BIGGEST_ALIGNMENT__ 16
// CHECK: #define __INT64_TYPE__
// CHECK: #define __INTPTR_TYPE__ long int
// LDBL128: #define __LDBL_MANT_DIG__ 113
// LDBL128: #define __LDBL_MAX_EXP__ 16384
// LDBL64: #define __LDBL_MANT_DIG__ 53
// LDBL64: #define __LDBL_MAX_EXP__ 1024
// LDBL128: #define __LONG_DOUBLE_128__ 1
// LDBL64-NOT: #define __LONG_DOUBLE_128__
// CHECK: #define __LONG_WIDTH__ 64
// CHECK: #define __LP64__ 1
// NETBSD: #define __NetBSD__ 1
// OPENBSD: #define __OpenBSD__ 1
// CHECK: #define __POINTER_WIDTH__ 64
// CHECK: #define __SIZEOF_INT128__ 16
// LDBL128: #define __SIZEOF_LONG_DOUBLE__ 16
// LDBL64: #define __SIZEOF_LONG_DOUBLE__ 8
// CHECK: #define __SIZEOF_LONG__ 8
// CHECK: #define __SIZEOF_POINTER__ 8
// CHECK: #define __SIZE_TYPE__ long unsigned int
// CHECK: #define __alpha 1
// CHECK: #define __alpha__ 1
// CHECK: #define __alpha_ev4__ 1
// LINUX: #define __linux 1
// LINUX: #define __linux__ 1
