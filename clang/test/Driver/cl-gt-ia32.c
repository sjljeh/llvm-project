// RUN: %clang_cl --target=x86_64-pc-windows-msvc /GT /c -### -- %s 2>&1 | FileCheck %s --check-prefix=GT --implicit-check-not="argument unused during compilation"
// GT: "-ffiber-safe-tls"

// RUN: %clang_cl --target=i686-pc-windows-msvc /arch:IA32 /c -### -- %s 2>&1 | FileCheck %s --check-prefix=IA32 --implicit-check-not="\"+sse\"" --implicit-check-not="\"+cmov\""
// IA32: "-target-cpu" "pentium"
