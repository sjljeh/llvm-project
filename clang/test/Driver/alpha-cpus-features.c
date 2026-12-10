// Verify Alpha CPU aliases (21064 through 21464), feature flags, -mtune=,
// -taso/-xtaso/-xtaso_short ELF forwarding, and clang-cl /Ap32 /Ap64.

// RUN: %clang --target=alpha-unknown-linux-gnu -mcpu=21064 -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV4
// RUN: %clang --target=alpha-unknown-linux-gnu -mcpu=21064a -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV45
// RUN: %clang --target=alpha-unknown-linux-gnu -march=21164a -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV56
// RUN: %clang --target=alpha-unknown-linux-gnu -march=21164pc -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=PCA56
// RUN: %clang --target=alpha-unknown-linux-gnu -march=21264 -mtune=21364 -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV6-TUNE-EV7
// RUN: %clang --target=alpha-unknown-linux-gnu -mcpu=21264a -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV67
// RUN: %clang --target=alpha-unknown-linux-gnu -mcpu=ev68cb -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV68
// RUN: %clang --target=alpha-unknown-linux-gnu -mcpu=21464 -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EV8

// RUN: %clang --target=alpha-unknown-linux-gnu -mbwx -mfix -mcix -mmvi -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=FEATS
// RUN: %clang --target=alpha-unknown-linux-gnu -mmax -mno-mvi -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NO-MAX

// RUN: %clang --target=alpha-unknown-linux-gnu -taso -### %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ELF-TASO
// RUN: %clang --target=alpha-unknown-linux-gnu -xtaso -### %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ELF-XTASO
// RUN: %clang --target=alpha-unknown-linux-gnu -xtaso_short -### %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ELF-XTASO-SHORT

// RUN: %clang_cl --target=alpha-pc-windows-msvc /Ap32 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=CL-AP32
// RUN: %clang_cl --target=alpha-pc-windows-msvc /Ap32 /Ap64 -### -- %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=CL-AP64

// EV4: "-target-cpu" "ev4"
// EV45: "-target-cpu" "ev45"
// EV56: "-target-cpu" "ev56"
// PCA56: "-target-cpu" "pca56"
// EV6-TUNE-EV7: "-target-cpu" "ev6"
// EV6-TUNE-EV7-SAME: "-tune-cpu" "ev7"
// EV67: "-target-cpu" "ev67"
// EV68: "-target-cpu" "ev68"
// EV8: "-target-cpu" "ev8"

// FEATS: "-target-feature" "+bwx"
// FEATS-SAME: "-target-feature" "+fix"
// FEATS-SAME: "-target-feature" "+cix"
// FEATS-SAME: "-target-feature" "+max"
// NO-MAX: "-target-feature" "-max"

// ELF-TASO: "-m" "elf64alpha"
// ELF-TASO-SAME: "--taso"
// ELF-XTASO: "-xtaso"
// ELF-XTASO: "-m" "elf64alpha"
// ELF-XTASO-SAME: "--taso"
// ELF-XTASO-SHORT: "-xtaso_short"
// ELF-XTASO-SHORT: "-m" "elf64alpha"
// ELF-XTASO-SHORT-SAME: "--taso"

// CL-AP32: "-target-feature" "+taso"
// CL-AP32-SAME: "-target-abi" "taso"
// CL-AP32: "-machine:alpha"

// CL-AP64-NOT: "-target-abi" "taso"
// CL-AP64: "-target-feature" "-taso"
// CL-AP64: "-machine:alpha64"
