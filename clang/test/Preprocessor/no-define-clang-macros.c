// RUN: %clang -dM -E -x c %s | FileCheck %s --check-prefix=DEFAULT
// RUN: %clang -fno-define-clang-macros -dM -E -x c %s | FileCheck %s --check-prefix=NO-CLANG --implicit-check-not="#define __clang__" --implicit-check-not="#define __clang_major__" --implicit-check-not="#define __clang_minor__" --implicit-check-not="#define __clang_patchlevel__" --implicit-check-not="#define __clang_version__"
// RUN: %clang -fno-define-clang-macros -fdefine-clang-macros -dM -E -x c %s | FileCheck %s --check-prefix=DEFAULT
// RUN: %clang_cl --target=x86_64-pc-windows-msvc -fno-define-clang-macros /clang:-dM /E %s | FileCheck %s --check-prefix=MSVC --implicit-check-not="#define __clang__" --implicit-check-not="#define __clang_major__" --implicit-check-not="#define __clang_minor__" --implicit-check-not="#define __clang_patchlevel__" --implicit-check-not="#define __clang_version__"
// RUN: %clang_cl --target=x86_64-pc-windows-msvc -fno-define-clang-macros -fdefine-clang-macros /clang:-dM /E %s | FileCheck %s --check-prefixes=DEFAULT,MSVC
// RUN: %clang_cc1 -fno-define-clang-macros -dM -E %s | FileCheck %s --check-prefix=NO-CLANG --implicit-check-not="#define __clang__" --implicit-check-not="#define __clang_major__" --implicit-check-not="#define __clang_minor__" --implicit-check-not="#define __clang_patchlevel__" --implicit-check-not="#define __clang_version__"
// RUN: %clang_cl --target=x86_64-pc-windows-msvc -fno-define-clang-macros /E %s | FileCheck %s --check-prefix=PP-NO-CLANG --implicit-check-not="clang_defined_marker"

// Verify PCH compatibility with -fno-define-clang-macros.
// RUN: %clang_cc1 -fno-define-clang-macros -emit-pch -o %t.pch %s
// RUN: %clang_cc1 -fno-define-clang-macros -include-pch %t.pch -fsyntax-only -verify %s
// expected-no-diagnostics

// DEFAULT-DAG: #define __clang__ 1
// DEFAULT-DAG: #define __clang_major__
// DEFAULT-DAG: #define __clang_minor__
// DEFAULT-DAG: #define __clang_patchlevel__
// DEFAULT-DAG: #define __clang_version__

// NO-CLANG: #define
// MSVC-DAG: #define _MSC_VER
// PP-NO-CLANG: int non_clang_marker;

// Verify PCH mismatch rejection when DefineClangMacros differs.
// RUN: not %clang_cc1 -include-pch %t.pch -fsyntax-only %s 2>&1 | FileCheck %s --check-prefix=PCH-MISMATCH
// PCH-MISMATCH: error: predefined __clang__ version macros was disabled in precompiled file

#ifdef __clang__
int clang_defined_marker;
#endif
int non_clang_marker;
