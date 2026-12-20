// RUN: %clang_cl --target=x86_64-pc-windows-msvc /GT /c -### -- %s 2>&1 | FileCheck %s --check-prefix=GT
// GT-NOT: argument unused during compilation
// GT: "-ffiber-safe-tls"

// RUN: %clang_cl --target=i686-pc-windows-msvc /arch:IA32 /c -### -- %s 2>&1 | FileCheck %s --check-prefix=IA32
// IA32: "-target-cpu" "pentium"
// IA32-NOT: "+sse"
// IA32-NOT: "+cmov"
