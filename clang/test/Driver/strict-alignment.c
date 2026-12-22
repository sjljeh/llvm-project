// Verify -f[no-]strict-alignment driver defaults for MSVC vs non-MSVC targets.
// RUN: %clang_cl -c -### -- %s 2>&1 | FileCheck -check-prefix=RELAXED %s
// RUN: %clang_cl -c -fstrict-alignment -### -- %s 2>&1 | FileCheck -check-prefix=STRICT %s
// RUN: %clang_cl -c -fno-strict-alignment -### -- %s 2>&1 | FileCheck -check-prefix=RELAXED %s
// RUN: %clang -### --target=x86_64-pc-windows-msvc %s 2>&1 | FileCheck -check-prefix=RELAXED %s
// RUN: %clang -### --target=x86_64-pc-windows-msvc -fstrict-alignment %s 2>&1 | FileCheck -check-prefix=STRICT %s
// RUN: %clang -### --target=x86_64-unknown-linux-gnu %s 2>&1 | FileCheck -check-prefix=STRICT %s
// RUN: %clang -### --target=x86_64-unknown-linux-gnu -fno-strict-alignment %s 2>&1 | FileCheck -check-prefix=RELAXED %s

// RELAXED: "-relaxed-alignment"
// STRICT-NOT: "-relaxed-alignment"
