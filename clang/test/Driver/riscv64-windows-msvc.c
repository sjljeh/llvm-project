// RUN: %clang --target=riscv64-pc-windows-msvc -### %s 2>&1 \
// RUN:   | FileCheck --check-prefix=DEFAULT %s
// DEFAULT: "-cc1"
// DEFAULT-SAME: "-triple" "riscv64-pc-windows-msvc{{[0-9.]*}}"
// DEFAULT-SAME: "-funwind-tables=2"
// DEFAULT-SAME: "-target-feature" "+m"
// DEFAULT-SAME: "-target-feature" "+a"
// DEFAULT-SAME: "-target-feature" "+f"
// DEFAULT-SAME: "-target-feature" "+d"
// DEFAULT-SAME: "-target-feature" "+c"
// DEFAULT-SAME: "-target-feature" "+zic64b"
// DEFAULT-SAME: "-target-feature" "+zicbom"
// DEFAULT-SAME: "-target-feature" "+zicbop"
// DEFAULT-SAME: "-target-feature" "+zicboz"
// DEFAULT-SAME: "-target-feature" "+zihintpause"
// DEFAULT-SAME: "-target-feature" "+zfhmin"
// DEFAULT-SAME: "-target-feature" "+zba"
// DEFAULT-SAME: "-target-feature" "+zbb"
// DEFAULT-SAME: "-target-feature" "+zbs"
// DEFAULT-SAME: "-target-feature" "+zkt"
// DEFAULT-SAME: "-target-feature" "-relax"
// DEFAULT-SAME: "-target-abi" "lp64d"
// DEFAULT-NOT: "-fno-signed-char"
// DEFAULT-NOT: "-fms-volatile"
// DEFAULT: lld-link{{(\.exe)?}}"
// DEFAULT-SAME: "-machine:riscv64"

// RUN: %clang_cl --target=riscv64-pc-windows-msvc /c -### -- %s 2>&1 \
// RUN:   | FileCheck --check-prefix=CL-DEFAULT %s
// CL-DEFAULT: "-cc1"
// CL-DEFAULT-SAME: "-triple" "riscv64-pc-windows-msvc{{[0-9.]*}}"
// CL-DEFAULT-SAME: "-funwind-tables=2"
// CL-DEFAULT-SAME: "-target-feature" "+zba"
// CL-DEFAULT-SAME: "-target-feature" "+zbb"
// CL-DEFAULT-SAME: "-target-feature" "+zbs"
// CL-DEFAULT-SAME: "-target-feature" "-v"
// CL-DEFAULT-SAME: "-target-feature" "-zimop"
// CL-DEFAULT-SAME: "-target-feature" "-relax"
// CL-DEFAULT-SAME: "-target-abi" "lp64d"
// CL-DEFAULT-NOT: "-fno-signed-char"
// CL-DEFAULT-NOT: "-fms-volatile"
// CL-DEFAULT-SAME: "-stack-protector" "2"

// /J switches char to unsigned on Windows RISC-V64.
// RUN: %clang_cl --target=riscv64-pc-windows-msvc /J /c -### -- %s 2>&1 \
// RUN:   | FileCheck --check-prefix=CL-UNSIGNED-CHAR %s
// CL-UNSIGNED-CHAR: "-cc1"
// CL-UNSIGNED-CHAR-SAME: "-fno-signed-char"

// Non-Windows RISC-V64 still defaults to unsigned char.
// RUN: %clang --target=riscv64-unknown-linux-gnu -c -### %s 2>&1 \
// RUN:   | FileCheck --check-prefix=LINUX-UNSIGNED-CHAR %s
// LINUX-UNSIGNED-CHAR: "-cc1"
// LINUX-UNSIGNED-CHAR-SAME: "-fno-signed-char"

// RUN: %clang_cl --target=riscv64-pc-windows-msvc /volatile:ms /c -### -- %s 2>&1 \
// RUN:   | FileCheck --check-prefix=VOLATILE-MS %s
// VOLATILE-MS: "-fms-volatile"

// RUN: %clang_cl --target=riscv64-pc-windows-msvc /volatile:iso /c -### -- %s 2>&1 \
// RUN:   | FileCheck --check-prefix=VOLATILE-ISO %s
// VOLATILE-ISO-NOT: "-fms-volatile"

// RUN: %clang_cl --target=riscv64-pc-windows-msvc /arch:RVA22 /c -### -- %s 2>&1 \
// RUN:   | FileCheck --check-prefix=ARCH-RVA22 %s
// ARCH-RVA22: "-target-feature" "+zba"
// ARCH-RVA22-SAME: "-target-feature" "+zbb"
// ARCH-RVA22-SAME: "-target-feature" "+zbs"
// ARCH-RVA22-SAME: "-target-feature" "-v"
// ARCH-RVA22-SAME: "-target-feature" "-zimop"

// RUN: %clang_cl --target=riscv64-pc-windows-msvc /arch:RVA23 /c -### -- %s 2>&1 \
// RUN:   | FileCheck --check-prefix=ARCH-RVA23 %s
// ARCH-RVA23: "-target-feature" "+v"
// ARCH-RVA23-SAME: "-target-feature" "+zicond"
// ARCH-RVA23-SAME: "-target-feature" "+zimop"
// ARCH-RVA23-SAME: "-target-feature" "+zawrs"
// ARCH-RVA23-SAME: "-target-feature" "+zfa"
// ARCH-RVA23-SAME: "-target-feature" "+zcb"
// ARCH-RVA23-SAME: "-target-feature" "+zcmop"

// RUN: %clang_cl --target=riscv64-pc-windows-msvc /guard:cf -### -- %s 2>&1 \
// RUN:   | FileCheck --check-prefix=GUARD-CF %s
// GUARD-CF: "-cfguard"
// GUARD-CF: lld-link{{(\.exe)?}}"
// GUARD-CF-SAME: "-machine:riscv64"
// GUARD-CF-SAME: "-guard:cf"

// RUN: %clang_cl --target=riscv64-pc-windows-msvc /arch:RVA23 /guard:shadowstack -### -- %s 2>&1 \
// RUN:   | FileCheck --check-prefix=GUARD-SS %s
// GUARD-SS: "-target-feature" "+zicfiss"
// GUARD-SS-SAME: "-fcf-protection=return"
// GUARD-SS: lld-link{{(\.exe)?}}"
// GUARD-SS-SAME: "-machine:riscv64"
// GUARD-SS-SAME: "-cetcompat"

// /guard:shadowstack followed by /guard:shadowstack- must not leak -cetcompat.
// RUN: %clang_cl --target=riscv64-pc-windows-msvc /arch:RVA23 /guard:shadowstack /guard:shadowstack- -### -- %s 2>&1 \
// RUN:   | FileCheck --check-prefix=GUARD-SS-OFF %s
// GUARD-SS-OFF: "-cc1"
// GUARD-SS-OFF-NOT: "+zicfiss"
// GUARD-SS-OFF-NOT: "-fcf-protection=return"
// GUARD-SS-OFF: lld-link{{(\.exe)?}}"
// GUARD-SS-OFF-NOT: "-cetcompat"

// /guard:shadowstack- followed by /guard:shadowstack re-enables -cetcompat.
// RUN: %clang_cl --target=riscv64-pc-windows-msvc /arch:RVA23 /guard:shadowstack- /guard:shadowstack -### -- %s 2>&1 \
// RUN:   | FileCheck --check-prefix=GUARD-SS-ON %s
// GUARD-SS-ON: "-cc1"
// GUARD-SS-ON-SAME: "+zicfiss"
// GUARD-SS-ON-SAME: "-fcf-protection=return"
// GUARD-SS-ON: lld-link{{(\.exe)?}}"
// GUARD-SS-ON-SAME: "-cetcompat"

// -fcf-protection=branch and -fcf-protection=full forward -forwardcficompat.
// RUN: %clang --target=riscv64-pc-windows-msvc -fcf-protection=branch -### %s 2>&1 \
// RUN:   | FileCheck --check-prefix=FCF-BRANCH %s
// FCF-BRANCH: "-fcf-protection=branch"
// FCF-BRANCH: lld-link{{(\.exe)?}}"
// FCF-BRANCH-SAME: "-forwardcficompat"

// RUN: %clang --target=riscv64-pc-windows-msvc -fcf-protection=full -### %s 2>&1 \
// RUN:   | FileCheck --check-prefix=FCF-FULL %s
// FCF-FULL: "-fcf-protection=full"
// FCF-FULL: lld-link{{(\.exe)?}}"
// FCF-FULL-SAME: "-forwardcficompat"

// RUN: %clang --target=riscv64-pc-windows-msvc -fcf-protection=branch -fcf-protection=none -### %s 2>&1 \
// RUN:   | FileCheck --check-prefix=FCF-NONE %s
// FCF-NONE: "-fcf-protection=none"
// FCF-NONE: lld-link{{(\.exe)?}}"
// FCF-NONE-NOT: "-forwardcficompat"

// RUN: not %clang_cl --target=riscv64-pc-windows-msvc /arch:RVA22 /guard:shadowstack /c -### -- %s 2>&1 \
// RUN:   | FileCheck --check-prefix=GUARD-SS-ERR %s
// GUARD-SS-ERR: error: unsupported option '/guard:shadowstack'

// RUN: not %clang --target=riscv64-pc-windows-msvc -march=rv64imaf_zcmp -c -### %s 2>&1 \
// RUN:   | FileCheck --check-prefix=ZCMP-ERR %s
// ZCMP-ERR: error: invalid arch name 'rv64imaf_zcmp', Zcmp and Zcmt extensions are not supported on Windows

// RUN: not %clang --target=riscv64-pc-windows-msvc -march=rv64imaf_zcmt -c -### %s 2>&1 \
// RUN:   | FileCheck --check-prefix=ZCMT-ERR %s
// ZCMT-ERR: error: invalid arch name 'rv64imaf_zcmt', Zcmp and Zcmt extensions are not supported on Windows
