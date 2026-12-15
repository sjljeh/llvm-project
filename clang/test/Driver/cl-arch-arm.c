// RUN: %clang_cl --target=thumbv7-pc-windows-msvc /arch:ARMv7VE -### -- %s 2>&1 | FileCheck --check-prefix=ARMV7VE %s
// RUN: %clang_cl --target=thumbv7-pc-windows-msvc /arch:VFPv4 -### -- %s 2>&1 | FileCheck --check-prefix=VFPV4 %s
// RUN: %clang_cl --target=thumbv7-pc-windows-msvc /arch:ARMv7VE /EP -Xclang -dM -- %s | FileCheck --check-prefix=DEF-V7VE %s
// RUN: %clang_cl --target=thumbv7-pc-windows-msvc /arch:VFPv4 /EP -Xclang -dM -- %s | FileCheck --check-prefix=DEF-VFPV4 %s

// ARMV7VE-NOT: argument unused during compilation
// ARMV7VE: "-target-feature" "+hwdiv"
// ARMV7VE: "-target-feature" "+hwdiv-arm"
// ARMV7VE: "-target-feature" "+virtualization"

// VFPV4-NOT: argument unused during compilation
// VFPV4: "-target-feature" "+vfp4"

// DEF-V7VE: #define _M_ARM_ARMV7VE 1
// DEF-V7VE: #define _M_ARM_FP 31

// DEF-VFPV4-NOT: _M_ARM_ARMV7VE
// DEF-VFPV4: #define _M_ARM_FP 40
