// Verify RISC-V64 Windows defaults to Microsoft C++ ABI (both explicit -msvc
// and unknown environment), while MinGW uses Itanium C++ ABI, and both accept
// ms_abi (CC_Win64) without warnings.

// RUN: %clang_cc1 -triple riscv64-pc-windows-msvc -x c++ -Werror -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=MSVC
// RUN: %clang_cc1 -triple riscv64-windows -x c++ -Werror -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=MSVC
// RUN: %clang_cc1 -triple riscv64-w64-windows-gnu -x c++ -Werror -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=MINGW

// MSVC: define dso_local noundef signext i32 @"?foo@@YAHH@Z"(i32 noundef signext %x)
// MINGW: define dso_local noundef signext i32 @_Z3fooi(i32 noundef signext %x)
int foo(int x) { return x + 1; }

// MSVC: define dso_local void @"?bar@@YAXXZ"()
// MINGW: define dso_local void @_Z3barv()
void __attribute__((ms_abi)) bar(void) {}
