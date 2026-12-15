// RUN: %clang_cl --target=aarch64-pc-windows-msvc /arm64EC -### -- %s 2>&1 | FileCheck --check-prefix=EC %s
// RUN: %clang_cl --target=aarch64-unknown-windows-msvc /arm64EC -### -- %s 2>&1 | FileCheck --check-prefix=EC-UNK %s
// RUN: %clang_cl --target=aarch64-pc-windows-msvc -### -- %s 2>&1 | FileCheck --check-prefix=ARM64 %s

// EC: "-triple" "arm64ec-pc-windows-msvc{{.*}}"
// EC-UNK: "-triple" "arm64ec-unknown-windows-msvc{{.*}}"
// ARM64: "-triple" "aarch64-pc-windows-msvc{{.*}}"
