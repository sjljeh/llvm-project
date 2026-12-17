// Verify Alpha CPU aliases (21064 through 21464), feature flags, and clang-cl
// alpha64 linker machine flag.

// RUN: %clang --target=alpha-unknown-linux-gnu -mcpu=21064 -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV4
// RUN: %clang --target=alpha-unknown-linux-gnu -mcpu=21064a -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV45
// RUN: %clang --target=alpha-unknown-linux-gnu -march=21164a -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV56
// RUN: %clang --target=alpha-unknown-linux-gnu -march=21164pc -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=PCA56
// RUN: %clang --target=alpha-unknown-linux-gnu -march=21264 -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV6
// RUN: %clang --target=alpha-unknown-linux-gnu -mcpu=21264a -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV67
// RUN: %clang --target=alpha-unknown-linux-gnu -mcpu=ev68cb -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV68
// RUN: %clang --target=alpha-unknown-linux-gnu -mcpu=21364 -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV7
// RUN: %clang --target=alpha-unknown-linux-gnu -mcpu=21464 -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV8

// RUN: %clang --target=alpha-unknown-linux-gnu -mbwx -mfix -mcix -mmvi -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=FEATS
// RUN: %clang --target=alpha-unknown-linux-gnu -mmax -mno-mvi -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NO-MAX

// RUN: %clang_cl --target=alpha64-pc-windows-msvc -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=CL-AXP64

// EV4: "-target-cpu" "ev4"
// EV45: "-target-cpu" "ev45"
// EV56: "-target-cpu" "ev56"
// PCA56: "-target-cpu" "pca56"
// EV6: "-target-cpu" "ev6"
// EV67: "-target-cpu" "ev67"
// EV68: "-target-cpu" "ev68"
// EV7: "-target-cpu" "ev7"
// EV8: "-target-cpu" "ev8"

// FEATS: "-target-feature" "+bwx"
// FEATS-SAME: "-target-feature" "+fix"
// FEATS-SAME: "-target-feature" "+cix"
// FEATS-SAME: "-target-feature" "+max"
// NO-MAX: "-target-feature" "-max"

// CL-AXP64: "-machine:alpha64"
