// Verify that clang-cl /W1, /W2, /W3 suppress non-MSVC Clang warnings after
// -Wall while preserving /W4 and subsequent /we, /w1..4, and -W overrides.

// RUN: %clang_cl /W3 -### -- %s 2>&1 | FileCheck -check-prefix=W3 %s
// RUN: %clang_cl /W2 -### -- %s 2>&1 | FileCheck -check-prefix=W3 %s
// RUN: %clang_cl /W1 -### -- %s 2>&1 | FileCheck -check-prefix=W3 %s
// W3: "-Wall"
// W3-SAME: "-Wno-ignored-pragma-intrinsic"
// W3-SAME: "-Wno-pragma-pack"
// W3-SAME: "-Wno-missing-braces"
// W3-SAME: "-Wno-writable-strings"
// W3-SAME: "-Wno-unused-function"
// W3-SAME: "-Wno-microsoft"
// W3-SAME: "-Wno-pointer-sign"
// W3-SAME: "-Wno-unused-value"
// W3-SAME: "-Wno-deprecated-non-prototype"
// W3-SAME: "-Wno-reorder"
// W3-SAME: "-Wno-extern-c-compat"
// W3-SAME: "-Wno-overloaded-virtual"
// W3-SAME: "-Wno-tautological-compare"
// W3-SAME: "-Wno-inconsistent-missing-override"
// W3-SAME: "-Wno-unknown-pragmas"
// W3-SAME: "-Wno-clang-cl-pch"
// W3-SAME: "-Wno-ignored-pragmas"
// W3-SAME: "-Wno-parentheses"
// W3-SAME: "-Wshift-op-parentheses"
// W3-SAME: "-Wno-sometimes-uninitialized"

// /W4 must still map to -WCL4 without the /W3 suppressions, including when
// overriding an earlier /W3 (/W3 /W4 and /W3 /Wall).
// RUN: %clang_cl /W4 -### -- %s 2>&1 | FileCheck -check-prefix=W4 %s
// RUN: %clang_cl /W3 /W4 -### -- %s 2>&1 | FileCheck -check-prefix=W4 %s
// RUN: %clang_cl /W3 /Wall -### -- %s 2>&1 | FileCheck -check-prefix=WALL %s
// W4: "-WCL4"
// W4-NOT: "-Wno-unused-function"
// W4-NOT: "-Wno-pointer-sign"
// WALL: "-Weverything"
// WALL-NOT: "-Wno-unused-function"
// WALL-NOT: "-Wno-pointer-sign"

// /W0 /W3 must not emit trailing -w disabling warnings.
// RUN: %clang_cl /W0 /W3 -### -- %s 2>&1 | FileCheck -check-prefix=W0W3 %s
// W0W3: "-Wall"
// W0W3-NOT: "-w"

// Explicit /we and /w1..3 flags after /W3 override the /W3 suppressions.
// RUN: %clang_cl /W3 /we4505 /w14057 -### -- %s 2>&1 | FileCheck -check-prefix=OVERRIDE %s
// OVERRIDE: "-Wno-unused-function"
// OVERRIDE-SAME: "-Wno-pointer-sign"
// OVERRIDE-SAME: "-Werror=unused-function"
// OVERRIDE-SAME: "-Wpointer-sign"

// Version-gated MSVC C5286/C5287 enum diagnostics in C mode:
// suppressed for compatibility version < 19.44, enabled for >= 19.44.
// RUN: %clang_cl /TC /W3 -fms-compatibility-version=19.29 -### -- %s 2>&1 | FileCheck -check-prefix=ENUM-OLD %s
// RUN: %clang_cl /TC /W3 -fms-compatibility-version=19.33 -### -- %s 2>&1 | FileCheck -check-prefix=ENUM-OLD %s
// ENUM-OLD: "-Wno-switch-constant-condition"
// ENUM-OLD-SAME: "-Wno-literal-range-underflow"
// ENUM-OLD-SAME: "-Wno-literal-range-compare"
// ENUM-OLD-SAME: "-Wno-implicit-enum-enum-cast"
// ENUM-OLD-SAME: "-Wno-enum-compare"

// RUN: %clang_cl /TC /W3 -fms-compatibility-version=19.44 -### -- %s 2>&1 | FileCheck -check-prefix=ENUM-NEW %s
// RUN: %clang_cl /TC /W3 -fms-compatibility-version=19.53 -### -- %s 2>&1 | FileCheck -check-prefix=ENUM-NEW %s
// ENUM-NEW: "-Wno-switch-constant-condition"
// ENUM-NEW-NOT: "-Wno-implicit-enum-enum-cast"
// ENUM-NEW-NOT: "-Wno-enum-compare"

// In C++ mode, MSVC /W3 does not warn on mixed-enum comparisons/arithmetic
// regardless of toolset version (C5054 is /W4).
// RUN: %clang_cl /TP /W3 -fms-compatibility-version=19.53 -### -- %s 2>&1 | FileCheck -check-prefix=ENUM-CPP %s
// ENUM-CPP: "-Wno-enum-compare"
// ENUM-CPP-SAME: "-Wno-enum-compare-conditional"
// ENUM-CPP-SAME: "-Wno-deprecated-enum-enum-conversion"
