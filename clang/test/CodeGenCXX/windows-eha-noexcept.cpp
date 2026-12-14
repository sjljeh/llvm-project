// REQUIRES: x86-registered-target
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.33 -fcxx-exceptions -fexceptions \
// RUN:   -fasync-exceptions -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=FH4-IR
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.33 -fcxx-exceptions -fexceptions \
// RUN:   -fasync-exceptions -fno-ms-cxx-eh4 -O2 -S -o - %s \
// RUN:   | FileCheck %s --check-prefix=FH3-ASM
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.33 -fcxx-exceptions -fexceptions \
// RUN:   -fasync-exceptions -O2 -S -o - %s \
// RUN:   | FileCheck %s --check-prefix=X86-ASM

extern void may_throw();
extern volatile int *g_ptr;
extern volatile int g_sink;

void eha_noexcept_call() noexcept { may_throw(); }
void eha_noexcept_hw_only() noexcept { g_sink = *g_ptr; }

// Under /EHa, noexcept functions with potentially-throwing calls use
// FuncInfo3/FuncInfo4 NoExcept metadata (without EHs bit) so C++ exceptions
// call std::terminate while async SEH faults can still unwind to outer frames.

// FH4-IR-LABEL: define dso_local void @"?eha_noexcept_call@@YAXXZ"()
// FH4-IR-SAME: #[[NOEXCEPT:[0-9]+]] personality ptr @__CxxFrameHandler4
// FH4-IR-NOT: cleanuppad
// FH4-IR: call void @"?may_throw@@YAXXZ"()
// FH4-IR: ret void
// FH4-IR-LABEL: define dso_local void @"?eha_noexcept_hw_only@@YAXXZ"()
// FH4-IR-NOT: personality
// FH4-IR: attributes #[[NOEXCEPT]] = { {{.*}}"msvc-cxx-eh4-noexcept"

// FH3-ASM-LABEL: "?eha_noexcept_call@@YAXXZ":
// FH3-ASM: .seh_handler __CxxFrameHandler3, @unwind, @except
// FH3-ASM: movq $-2, 32(%rsp)
// FH3-ASM: "$cppxdata$?eha_noexcept_call@@YAXXZ":
// FH3-ASM: .long{{[ \t]+}}32{{[ \t]+}}# UnwindHelp
// FH3-ASM: .long{{[ \t]+}}4{{[ \t]+}}# EHFlags

// X86-ASM-LABEL: "?eha_noexcept_call@@YAXXZ":
// X86-ASM: movl %eax, %fs:0
// X86-ASM: "L__ehtable$?eha_noexcept_call@@YAXXZ":
// X86-ASM: .long{{[ \t]+}}4{{[ \t]+}}# EHFlags
