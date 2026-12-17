// Verify /QA<cpu> and /QAieee* do not clobber each other in either order,
// produce no unused-argument warnings, and /QAieee* is Alpha-only.

// RUN: %clang_cl --target=alpha-pc-windows-msvc /QA21164 /QAieee -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefixes=EV5,IEEE-STRICT,NO-UNUSED
// RUN: %clang_cl --target=alpha-pc-windows-msvc /QAieee /QA21164 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefixes=EV5,IEEE-STRICT,NO-UNUSED
// RUN: %clang_cl --target=alpha-pc-windows-msvc /QAieee /QAieee0 /QA21164a -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefixes=EV56,IEEE-IGNORE,NO-UNUSED
// RUN: %clang_cl --target=alpha-pc-windows-msvc /QA21064 /QA21164 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefixes=EV5,NO-UNUSED
// RUN: %clang_cl --target=alpha-pc-windows-msvc /QA21164 -mcpu=ev6 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefixes=EV6,NO-UNUSED
// RUN: %clang_cl --target=alpha-pc-windows-msvc -mcpu=ev6 /QA21164 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefixes=EV5,NO-UNUSED
// RUN: %clang_cl --target=x86_64-pc-windows-msvc /QAieee -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NON-ALPHA

// EV5: "-target-cpu" "ev5"
// EV56: "-target-cpu" "ev56"
// EV6: "-target-cpu" "ev6"
// IEEE-STRICT: "-ffp-exception-behavior=strict"
// IEEE-STRICT-SAME: "-fdenormal-fp-math=ieee"
// IEEE-IGNORE: "-ffp-exception-behavior=ignore"
// IEEE-IGNORE-SAME: "-fdenormal-fp-math=positive-zero"
// NO-UNUSED-NOT: argument unused during compilation
// NON-ALPHA-NOT: "-ffp-exception-behavior=strict"
// NON-ALPHA-NOT: "-fdenormal-fp-math=ieee"
