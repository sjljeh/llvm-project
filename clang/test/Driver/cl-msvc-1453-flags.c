// REQUIRES: x86-registered-target, aarch64-registered-target

// === /arch:AVX10.1 & /arch:AVX10.2 with /vlen=* ===
// RUN: %clang_cl -m64 --target=x86_64-pc-windows-msvc /arch:AVX10.1 -### -- %s 2>&1 | FileCheck --check-prefix=AVX10_1 %s
// RUN: %clang_cl -m64 --target=x86_64-pc-windows-msvc /arch:AVX10.1 /vlen=256 -### -- %s 2>&1 | FileCheck --check-prefix=AVX10_1 %s
// RUN: %clang_cl -m64 --target=x86_64-pc-windows-msvc /arch:AVX10.1 /vlen -### -- %s 2>&1 | FileCheck --check-prefix=AVX10_1 %s
// AVX10_1: "-target-cpu" "sapphirerapids"
// AVX10_1-SAME: "-mprefer-vector-width=256"
// AVX10_1-SAME: "-target-feature" "-amx-tile"
// AVX10_1-SAME: "-target-feature" "+avx10.1"

// RUN: %clang_cl -m64 --target=x86_64-pc-windows-msvc /arch:AVX10.1 /vlen=512 -### -- %s 2>&1 | FileCheck --check-prefix=AVX10_1_512 %s
// AVX10_1_512: "-target-cpu" "sapphirerapids"
// AVX10_1_512-SAME: "-mprefer-vector-width=512"
// AVX10_1_512-SAME: "-target-feature" "-amx-tile"
// AVX10_1_512-SAME: "-target-feature" "+avx10.1"

// RUN: %clang_cl -m64 --target=x86_64-pc-windows-msvc /arch:AVX10.2 -### -- %s 2>&1 | FileCheck --check-prefix=AVX10_2 %s
// RUN: %clang_cl -m64 --target=x86_64-pc-windows-msvc /arch:AVX10.2 /vlen=256 -### -- %s 2>&1 | FileCheck --check-prefix=AVX10_2 %s
// RUN: %clang_cl -m64 --target=x86_64-pc-windows-msvc /arch:AVX10.2 /vlen -### -- %s 2>&1 | FileCheck --check-prefix=AVX10_2 %s
// AVX10_2: "-target-cpu" "sapphirerapids"
// AVX10_2-SAME: "-mprefer-vector-width=256"
// AVX10_2-SAME: "-target-feature" "-amx-tile"
// AVX10_2-SAME: "-target-feature" "+avx10.2"

// RUN: %clang_cl -m64 --target=x86_64-pc-windows-msvc /arch:AVX10.2 /vlen=512 -### -- %s 2>&1 | FileCheck --check-prefix=AVX10_2_512 %s
// AVX10_2_512: "-target-cpu" "sapphirerapids"
// AVX10_2_512-SAME: "-mprefer-vector-width=512"
// AVX10_2_512-SAME: "-target-feature" "-amx-tile"
// AVX10_2_512-SAME: "-target-feature" "+avx10.2"

// Verify __AVX10_VER__ and __AVX10_1__ / __AVX10_2__ macros (including with /vlen=512):
// RUN: %clang_cl --target=x86_64-pc-windows-msvc /arch:AVX10.1 /vlen=512 /E /clang:-dM -- %s | FileCheck --check-prefix=MACRO-AVX10_1 %s
// MACRO-AVX10_1-NOT: #define __AMX_TILE__
// MACRO-AVX10_1: #define __AVX10_1__ 1
// MACRO-AVX10_1: #define __AVX10_VER__ 1

// RUN: %clang_cl --target=x86_64-pc-windows-msvc /arch:AVX10.2 /vlen=512 /E /clang:-dM -- %s | FileCheck --check-prefix=MACRO-AVX10_2 %s
// MACRO-AVX10_2-NOT: #define __AMX_TILE__
// MACRO-AVX10_2: #define __AVX10_1__ 1
// MACRO-AVX10_2: #define __AVX10_2__ 1
// MACRO-AVX10_2: #define __AVX10_VER__ 2

// === x64 /arch:<isa>+APX and /feature:APX ===
// RUN: %clang_cl --target=x86_64-pc-windows-msvc /arch:AVX2+APX -### -- %s 2>&1 | FileCheck --check-prefix=AVX2-APX %s
// AVX2-APX-NOT: invalid /arch: argument
// AVX2-APX: "-target-cpu" "haswell"
// AVX2-APX-SAME: "-target-feature" "+egpr" "-target-feature" "+push2pop2" "-target-feature" "+ppx" "-target-feature" "+ndd" "-target-feature" "+ccmp" "-target-feature" "+nf" "-target-feature" "+cf" "-target-feature" "+zu" "-target-feature" "+jmpabs"

// RUN: %clang_cl --target=x86_64-pc-windows-msvc /arch:AVX10.2+APX /vlen=512 -### -- %s 2>&1 | FileCheck --check-prefix=AVX10_2-APX %s
// AVX10_2-APX-NOT: invalid /arch: argument
// AVX10_2-APX: "-target-cpu" "sapphirerapids"
// AVX10_2-APX-SAME: "-target-feature" "+egpr"
// AVX10_2-APX-SAME: "-mprefer-vector-width=512"
// AVX10_2-APX-SAME: "-target-feature" "-amx-tile"
// AVX10_2-APX-SAME: "-target-feature" "+avx10.2"

// RUN: %clang_cl --target=x86_64-pc-windows-msvc /feature:APX -### -- %s 2>&1 | FileCheck --check-prefix=FEAT-APX %s
// FEAT-APX: "-target-feature" "+egpr" "-target-feature" "+push2pop2" "-target-feature" "+ppx" "-target-feature" "+ndd" "-target-feature" "+ccmp" "-target-feature" "+nf" "-target-feature" "+cf" "-target-feature" "+zu" "-target-feature" "+jmpabs"

// RUN: %clang_cl --target=x86_64-pc-windows-msvc /feature:APX /E /clang:-dM -- %s | FileCheck --check-prefix=MACRO-APX %s
// MACRO-APX: #define __APX_F__ 1
// MACRO-APX: #define __EGPR__ 1

// RUN: not %clang_cl --target=i686-pc-windows-msvc /feature:APX -### -- %s 2>&1 | FileCheck --check-prefix=FEAT-APX-X86 %s
// FEAT-APX-X86: error: unsupported option

// === ARM64 /guard:signret[-] and /forceInterlockedFunctions[-] ===
// RUN: %clang_cl --target=aarch64-pc-windows-msvc /guard:signret /forceInterlockedFunctions -Werror -### -- %s 2>&1 | FileCheck --check-prefix=ARM64-GUARD %s
// ARM64-GUARD-NOT: unused during compilation
// ARM64-GUARD-DAG: "-msign-return-address=non-leaf"
// ARM64-GUARD-DAG: "-msign-return-address-key=b_key"
// ARM64-GUARD-DAG: "-target-feature" "+outline-atomics"

// RUN: %clang_cl --target=aarch64-pc-windows-msvc /guard:signret /guard:signret- /forceInterlockedFunctions- -Werror -### -- %s 2>&1 | FileCheck --check-prefix=ARM64-GUARD-OFF %s
// ARM64-GUARD-OFF-NOT: -msign-return-address=
// ARM64-GUARD-OFF: "-target-feature" "-outline-atomics"

// RUN: not %clang_cl --target=x86_64-pc-windows-msvc /guard:signret -### -- %s 2>&1 | FileCheck --check-prefix=SIGNRET-X64 %s
// SIGNRET-X64: error: unsupported option '/guard:signret' for target

// RUN: %clang_cl --target=x86_64-pc-windows-msvc /forceInterlockedFunctions -### -- %s 2>&1 | FileCheck --check-prefix=OUTLINE-X64 %s
// OUTLINE-X64: warning: 'x86_64' does not support '-moutline-atomics'; flag ignored

void f(void) {}
