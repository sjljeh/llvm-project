// RUN: %clang -### --target=ia64-unknown-linux-gnu -mconstant-gp -mauto-pic -mvolatile-asm-stop -mfixed-range=f32-f127 %s 2>&1 | FileCheck --check-prefix=LINUX %s
// LINUX: "-target-feature" "+constant-gp"
// LINUX: "-target-feature" "+auto-pic"
// LINUX: "-target-feature" "+volatile-asm-stop"
// LINUX: "-target-feature" "+reserve-f32-f127"

// RUN: %clang_cl -### --target=ia64-pc-windows-msvc /G1 /QIPF_fr32 /QIPF_noPIC /QIPF_restrict_plabels /typedil- /Zx /QIPF_B /QIPF_C /c -- %s 2>&1 | FileCheck --check-prefix=MSVC %s
// MSVC: "-target-cpu" "itanium1"
// MSVC: "-target-feature" "+reserve-f32-f127"
// MSVC: "-mstack-probe-size=8192"
// MSVC-NOT: argument unused during compilation
// MSVC-NOT: ignoring unknown option

// RUN: %clang --target=ia64-pc-windows-msvc -dM -E %s | FileCheck --check-prefix=WINMACROS %s
// WINMACROS: #define _M_IA64 64200
// WINMACROS: #define _WIN64 1
// WINMACROS: #define __SIZEOF_LONG_DOUBLE__ 8
// WINMACROS: #define __SIZEOF_LONG__ 4
// WINMACROS-NOT: #define _IA64_

// RUN: %clang --target=ia64-unknown-linux-gnu -dM -E %s | FileCheck --check-prefix=ELFMACROS %s
// ELFMACROS: #define _LP64 1
// ELFMACROS: #define __SIZEOF_LONG_DOUBLE__ 16
// ELFMACROS: #define __SIZEOF_LONG__ 8
// ELFMACROS: #define __itanium__ 1
