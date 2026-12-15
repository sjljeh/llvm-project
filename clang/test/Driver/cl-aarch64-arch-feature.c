// REQUIRES: aarch64-registered-target

// === ARM64 /arch:armv8.x, /arch:armv9.x[+feature], and /feature:* ===
// RUN: %clang_cl --target=aarch64-pc-windows-msvc /arch:armv8.0 -### -- %s 2>&1 | FileCheck --check-prefix=ARM-V80 %s
// ARM-V80: "-target-feature" "+v8a"

// RUN: %clang_cl --target=aarch64-pc-windows-msvc /arch:armv9.2+sme -### -- %s 2>&1 | FileCheck --check-prefix=ARM-V92-SME %s
// ARM-V92-SME: "-target-feature" "+v9.2a"
// ARM-V92-SME-DAG: "-target-feature" "+sme"

// RUN: %clang_cl --target=aarch64-pc-windows-msvc /arch:armv9.5 -### -- %s 2>&1 | FileCheck --check-prefix=ARM-V95 %s
// ARM-V95: "-target-feature" "+v9.5a"

// RUN: %clang_cl --target=aarch64-pc-windows-msvc /feature:sme+cssc+faminmax+lse+rcpc+rcpc2 -### -- %s 2>&1 | FileCheck --check-prefix=ARM-FEATS %s
// ARM-FEATS-DAG: "-target-feature" "+sme"
// ARM-FEATS-DAG: "-target-feature" "+cssc"
// ARM-FEATS-DAG: "-target-feature" "+faminmax"
// ARM-FEATS-DAG: "-target-feature" "+lse"
// ARM-FEATS-DAG: "-target-feature" "+rcpc"
// ARM-FEATS-DAG: "-target-feature" "+rcpc-immo"

void f(void) {}
