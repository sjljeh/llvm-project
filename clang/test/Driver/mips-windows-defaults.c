// Verify Windows MIPS driver defaults: non-abicalls (+noabicalls), FR=0 FP32
// (no +fpxx / +nooddspreg forced by driver), -mlong-calls support, clean
// R4000/R4400/R10000 CPU feature selection, and O32 -mfp64 on MIPS IV.
// RUN: %clang --target=mipsel-pc-windows-msvc -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=DEFAULT
// RUN: %clang --target=mipsel-pc-windows-msvc -mlong-calls -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=LONGCALL
// RUN: %clang --target=mipsel-pc-windows-msvc -mcpu=r4000 -E -dM %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=R4000-MACROS
// RUN: %clang --target=mipsel-pc-windows-msvc -mcpu=r10000 -E -dM %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=R10000-MACROS
// RUN: %clang --target=mipsel-pc-windows-msvc -mcpu=r10000 -mfp64 -E -dM %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=R10000-FP64

// DEFAULT: "-target-cpu" "mips2"
// DEFAULT: "-target-feature" "+noabicalls"
// DEFAULT-NOT: "-noabicalls"
// DEFAULT-NOT: "+fpxx"
// DEFAULT-NOT: "+nooddspreg"

// LONGCALL-NOT: warning: ignoring '-mlong-calls'
// LONGCALL: "-target-feature" "+noabicalls"
// LONGCALL: "-target-feature" "+long-calls"

// R4000-MACROS-NOT: is not a recognized feature
// R4000-MACROS-NOT: #define __mips_abicalls
// R4000-MACROS: #define _M_MRX000 4000
// R4000-MACROS: #define __mips_fpr 32

// R10000-MACROS-NOT: is not a recognized feature
// R10000-MACROS-NOT: #define __mips_abicalls
// R10000-MACROS: #define _M_MRX000 10000
// R10000-MACROS: #define __mips_fpr 32

// R10000-FP64-NOT: error:
// R10000-FP64: #define __mips_fpr 64
