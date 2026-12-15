// RUN: %clang_cc1 -E -dM -triple x86_64-pc-windows-msvc -fms-compatibility -fms-compatibility-version=19.40 -fms-conforming-preprocessor %s | FileCheck --check-prefix=MACRO-CONF %s
// MACRO-CONF: #define _MSVC_TRADITIONAL 0

// RUN: %clang_cc1 -E -dM -triple x86_64-pc-windows-msvc -fms-compatibility -fms-compatibility-version=19.40 %s | FileCheck --check-prefix=MACRO-TRAD %s
// MACRO-TRAD: #define _MSVC_TRADITIONAL 1
