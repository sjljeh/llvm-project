// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -cfguard -E -dM %s | FileCheck %s --check-prefix=CFGUARD
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -E -dM %s | FileCheck %s --check-prefix=NO-CFGUARD
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -cfguard-no-checks -E -dM %s | FileCheck %s --check-prefix=NO-CFGUARD

// CFGUARD: #define _CONTROL_FLOW_GUARD 1
// NO-CFGUARD-NOT: _CONTROL_FLOW_GUARD
