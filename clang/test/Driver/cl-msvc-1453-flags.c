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

// === ARM64 /arch:armv8.x, /arch:armv9.x[+feature], and /feature:* ===
// RUN: %clang_cl --target=aarch64-pc-windows-msvc /arch:armv8.0 -### -- %s 2>&1 | FileCheck --check-prefix=ARM-V80 %s
// ARM-V80: "-target-feature" "+v8a"

// RUN: %clang_cl --target=aarch64-pc-windows-msvc /arch:armv9.2+sme -### -- %s 2>&1 | FileCheck --check-prefix=ARM-V92-SME %s
// ARM-V92-SME: "-target-feature" "+v9.2a"
// ARM-V92-SME-DAG: "-target-feature" "+sme"

// RUN: %clang_cl --target=aarch64-pc-windows-msvc /arch:armv9.5 -### -- %s 2>&1 | FileCheck --check-prefix=ARM-V95 %s
// ARM-V95: "-target-feature" "+v9.5a"

// RUN: %clang_cl --target=aarch64-pc-windows-msvc /feature:sme+cssc+faminmax+lse+rcpc+rcpc2 -### -- %s 2>&1 | FileCheck --check-prefix=ARM-FEATS %s
// ARM-FEATS-DAG: "-target-feature" "+sme"
// ARM-FEATS-DAG: "-target-feature" "+cssc"
// ARM-FEATS-DAG: "-target-feature" "+faminmax"
// ARM-FEATS-DAG: "-target-feature" "+lse"
// ARM-FEATS-DAG: "-target-feature" "+rcpc"
// ARM-FEATS-DAG: "-target-feature" "+rcpc-immo"

// === /ZH:SHA384 & /ZH:SHA512 ===
// RUN: %clang_cl /ZH:SHA384 /c -### -- %s 2>&1 | FileCheck --check-prefix=ZH384 %s
// ZH384: "-gsrc-hash=sha384"
// RUN: %clang_cl /ZH:SHA512 /c -### -- %s 2>&1 | FileCheck --check-prefix=ZH512 %s
// ZH512: "-gsrc-hash=sha512"

// === High-value VS18 14.53 flags ===
// RUN: %clang_cl --target=x86_64-pc-windows-msvc /TP /std:c++23preview /templateDepth:256 /limitTemplateNotes:10 /jumptablerdata /EHscr /Gu /fastfail /fastfail- /presetPadding /abi:latest /Qspectre-jmp /Qspectre-jmp- /Zc:__super /Zc:__super- /Zc:__if_exists /Zc:__if_exists- /Zc:functionToObjectPtr /Zc:functionToObjectPtr- /Zc:immediateEscalation /Zc:immediateEscalation- /Zc:cmath -Werror -### -- %s 2>&1 | FileCheck --check-prefix=VS18-FLAGS %s
// VS18-FLAGS-NOT: unused during compilation
// VS18-FLAGS-DAG: "-std=c++23"
// VS18-FLAGS-DAG: "-ftemplate-depth=256"
// VS18-FLAGS-DAG: "-ftemplate-backtrace-limit=10"
// VS18-FLAGS-DAG: "-fcxx-exceptions"
// VS18-FLAGS-DAG: "-fexceptions"
// VS18-FLAGS-DAG: "-fexternc-nounwind"
// VS18-FLAGS-DAG: "-ftrivial-auto-var-init=zero"
// VS18-FLAGS-DAG: "-D_MSVC_LIBC_MATH=1"

// RUN: %clang_cl --target=x86_64-pc-windows-msvc /presetPadding /presetPadding- /Zc:cmath /Zc:cmath- /Gu- /EHr /abi:default -Werror -### -- %s 2>&1 | FileCheck --check-prefix=VS18-NEG %s
// VS18-NEG-NOT: unused during compilation
// VS18-NEG-NOT: -D_MSVC_LIBC_MATH=1
// VS18-NEG: "-ftrivial-auto-var-init=uninitialized"

// RUN: not %clang_cl --target=x86_64-pc-windows-msvc /abi:bogus -### -- %s 2>&1 | FileCheck --check-prefix=ABI-ERR %s
// ABI-ERR: error: invalid value 'bogus' in '/abi:'

// RUN: %clang_cl --target=x86_64-pc-windows-msvc /fsanitize-coverage-ignorelist=%s -### -- %s 2>&1 | FileCheck --check-prefix=COV-IGN %s
// COV-IGN-NOT: no such file or directory

// RUN: %clang_cl --target=aarch64-pc-windows-msvc /guard:signret /forceInterlockedFunctions -Werror -### -- %s 2>&1 | FileCheck --check-prefix=ARM64-VS18 %s
// ARM64-VS18-NOT: unused during compilation
// ARM64-VS18-DAG: "-msign-return-address=non-leaf"
// ARM64-VS18-DAG: "-msign-return-address-key=b_key"
// ARM64-VS18-DAG: "-target-feature" "+outline-atomics"

// RUN: %clang_cl --target=aarch64-pc-windows-msvc /guard:signret /guard:signret- /forceInterlockedFunctions- -Werror -### -- %s 2>&1 | FileCheck --check-prefix=ARM64-VS18-OFF %s
// ARM64-VS18-OFF-NOT: -msign-return-address=
// ARM64-VS18-OFF: "-target-feature" "-outline-atomics"

// RUN: not %clang_cl --target=x86_64-pc-windows-msvc /guard:signret -### -- %s 2>&1 | FileCheck --check-prefix=SIGNRET-X64 %s
// SIGNRET-X64: error: unsupported option '/guard:signret' for target

void f(void) {}
