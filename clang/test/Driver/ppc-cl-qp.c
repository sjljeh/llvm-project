// Verify /QP and -mcpu= obey last-flag-wins ordering and accept 603e/604e.

// RUN: %clang_cl --target=powerpcle-pc-windows-msvc /QP604 -mcpu=603 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=CPU603
// RUN: %clang_cl --target=powerpcle-pc-windows-msvc -mcpu=603 /QP604 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=CPU604
// RUN: %clang_cl --target=powerpcle-pc-windows-msvc /QP603e -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=CPU603E
// RUN: %clang_cl --target=powerpcle-pc-windows-msvc /QP604e -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=CPU604E

// CPU603: "-target-cpu" "603"
// CPU604: "-target-cpu" "604"
// CPU603E: "-target-cpu" "603e"
// CPU604E: "-target-cpu" "604e"
