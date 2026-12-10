// Verify that clang-cl disables default /GS stack-protector instrumentation
// when targeting legacy MSVC versions (< 13.0) whose CRTs predate /GS, while
// still honoring an explicit /GS and keeping /GS enabled by default for
// modern MSVC versions (>= 13.0).

// RUN: %clang_cl --target=alpha-pc-windows-msvc -fmsc-version=1200 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NO-GS
// RUN: %clang_cl --target=alpha-pc-windows-msvc12.0 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NO-GS
// RUN: %clang_cl --target=alpha-pc-windows-msvc -fms-compatibility-version=12.0 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NO-GS
// RUN: %clang_cl --target=mipsel-pc-windows-msvc -fmsc-version=1000 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NO-GS
// RUN: %clang_cl --target=powerpcle-pc-windows-msvc -fmsc-version=1000 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NO-GS
// RUN: %clang_cl --target=alpha-pc-windows-msvc -fmsc-version=1200 /GS -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=HAS-GS
// RUN: %clang_cl --target=alpha-pc-windows-msvc -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=HAS-GS

// NO-GS-NOT: "-stack-protector"
// HAS-GS: "-stack-protector" "2"
