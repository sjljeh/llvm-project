// Verify Alpha CPU/feature predefined macros and lock-free atomic widths.

// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -E -dM %s | FileCheck %s --check-prefix=GENERIC
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -target-cpu ev4 -E -dM %s | FileCheck %s --check-prefix=EV4
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -target-cpu 21064a -E -dM %s | FileCheck %s --check-prefix=EV4
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -target-cpu ev5 -E -dM %s | FileCheck %s --check-prefix=EV5
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -target-cpu ev56 -E -dM %s | FileCheck %s --check-prefix=EV56
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -target-cpu pca56 -E -dM %s | FileCheck %s --check-prefix=PCA56
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -target-cpu ev6 -E -dM %s | FileCheck %s --check-prefix=EV6
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -target-cpu ev67 -E -dM %s | FileCheck %s --check-prefix=EV67
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -target-cpu ev68cb -E -dM %s | FileCheck %s --check-prefix=EV67
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -target-cpu ev7 -E -dM %s | FileCheck %s --check-prefix=EV7
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -target-cpu ev8 -E -dM %s | FileCheck %s --check-prefix=EV8
// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -fms-compatibility -E -dM %s | FileCheck %s --check-prefix=WIN64
// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -target-feature +taso -Werror=atomic-alignment -emit-llvm -o - %s | FileCheck %s --check-prefix=ATOMICS

// GENERIC: #define __CLANG_ATOMIC_INT_LOCK_FREE 2
// GENERIC: #define __CLANG_ATOMIC_LLONG_LOCK_FREE 2
// GENERIC-NOT: #define __alpha_bwx__
// GENERIC-NOT: #define __alpha_cix__
// GENERIC-NOT: #define __alpha_fix__
// GENERIC-NOT: #define __alpha_max__

// EV4-NOT: #define __alpha_bwx__
// EV4: #define __alpha_ev4__ 1

// EV5-NOT: #define __alpha_bwx__
// EV5: #define __alpha_ev5__ 1

// EV56: #define __alpha_bwx__ 1
// EV56: #define __alpha_ev5__ 1
// EV56-NOT: #define __alpha_max__

// PCA56: #define __alpha_bwx__ 1
// PCA56: #define __alpha_ev5__ 1
// PCA56-NOT: #define __alpha_fix__
// PCA56: #define __alpha_max__ 1

// EV6: #define __alpha_bwx__ 1
// EV6-NOT: #define __alpha_cix__
// EV6: #define __alpha_ev6__ 1
// EV6: #define __alpha_fix__ 1
// EV6: #define __alpha_max__ 1

// EV67: #define __alpha_bwx__ 1
// EV67: #define __alpha_cix__ 1
// EV67: #define __alpha_ev6__ 1
// EV67: #define __alpha_fix__ 1
// EV67: #define __alpha_max__ 1

// EV7: #define __alpha_ev6__ 1
// EV7: #define __alpha_ev7__ 1
// EV7-NOT: #define __alpha_ev8__

// EV8: #define __alpha_ev6__ 1
// EV8: #define __alpha_ev7__ 1
// EV8: #define __alpha_ev8__ 1

// WIN64: #define _M_ALPHA 1
// WIN64: #define _M_ALPHA64 1
// WIN64: #define _M_AXP64 1

_Static_assert(__CLANG_ATOMIC_INT_LOCK_FREE == 2, "32-bit atomics must be lock-free");
_Static_assert(__CLANG_ATOMIC_LLONG_LOCK_FREE == 2, "64-bit atomics must be lock-free");

// ATOMICS-LABEL: define dso_local zeroext i1 @cas32(ptr noundef %p, ptr noundef %exp, i32 noundef signext %des)
// ATOMICS: cmpxchg ptr %{{.*}}, i32 %{{.*}}, i32 %{{.*}} seq_cst seq_cst
_Bool cas32(int *p, int *exp, int des) {
  return __atomic_compare_exchange_n(p, exp, des, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

// ATOMICS-LABEL: define dso_local zeroext i1 @cas64(ptr noundef %p, ptr noundef %exp, i64 noundef %des)
// ATOMICS: cmpxchg ptr %{{.*}}, i64 %{{.*}}, i64 %{{.*}} seq_cst seq_cst
_Bool cas64(long long *p, long long *exp, long long des) {
  return __atomic_compare_exchange_n(p, exp, des, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
