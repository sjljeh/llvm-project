// REQUIRES: x86-registered-target
//
// Pre-MSVC 2005 (VC2/VC4/VC6/VC7.x, -fms-compatibility-version < 14.0) x86-32
// CRTs only export __CxxFrameHandler and require FuncInfo MagicNumber
// 0x19930520 (28-byte FuncInfo without ESTypeList/EHFlags).
//
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-compatibility-version=10.0 \
// RUN:   -fexceptions -fcxx-exceptions -O2 -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=LEGACY-IR
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-compatibility-version=12.0 \
// RUN:   -fexceptions -fcxx-exceptions -O2 -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=LEGACY-IR
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-compatibility-version=13.10 \
// RUN:   -fexceptions -fcxx-exceptions -O2 -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=LEGACY-IR
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-compatibility-version=10.0 \
// RUN:   -fexceptions -fcxx-exceptions -O2 -S -o - %s \
// RUN:   | FileCheck %s --check-prefix=LEGACY-ASM
//
// MSVC 2005+ (>= 14.0) and default compatibility use __CxxFrameHandler3 and
// MagicNumber 0x19930522 (36-byte FuncInfo with ESTypeList and EHFlags).
//
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-compatibility-version=14.0 \
// RUN:   -fexceptions -fcxx-exceptions -O2 -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=MODERN-IR
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fexceptions -fcxx-exceptions \
// RUN:   -O2 -S -o - %s | FileCheck %s --check-prefix=MODERN-ASM

struct D {
  int x;
  ~D();
};

extern void may_throw();
extern int use_int(int);

int test_catch() {
  try {
    D d{1};
    may_throw();
    return 0;
  } catch (int e) {
    return use_int(e);
  }
}

void test_noexcept() noexcept {
  may_throw();
}

// LEGACY-IR-LABEL: define dso_local noundef i32 @"?test_catch@@YAHXZ"()
// LEGACY-IR-SAME:  personality ptr @__CxxFrameHandler
// LEGACY-IR-LABEL: define dso_local void @"?test_noexcept@@YAXXZ"()
// LEGACY-IR-SAME:  personality ptr @__CxxFrameHandler
// LEGACY-IR:       call void @"?terminate@@YAXXZ"()

// LEGACY-ASM-LABEL: "L__ehtable$?test_catch@@YAHXZ":
// LEGACY-ASM-NEXT:  .long 429065504 # MagicNumber
// LEGACY-ASM-NEXT:  .long 3 # MaxState
// LEGACY-ASM-NEXT:  .long "$stateUnwindMap$?test_catch@@YAHXZ" # UnwindMap
// LEGACY-ASM-NEXT:  .long 1 # NumTryBlocks
// LEGACY-ASM-NEXT:  .long "$tryMap$?test_catch@@YAHXZ" # TryBlockMap
// LEGACY-ASM-NEXT:  .long 0 # IPMapEntries
// LEGACY-ASM-NEXT:  .long 0 # IPToStateXData
// LEGACY-ASM-NEXT:  "$stateUnwindMap$?test_catch@@YAHXZ":
// LEGACY-ASM-NOT:   ESTypeList
// LEGACY-ASM-NOT:   EHFlags
// LEGACY-ASM-LABEL: "___ehhandler$?test_catch@@YAHXZ":
// LEGACY-ASM:       jmp ___CxxFrameHandler

// MODERN-IR-LABEL: define dso_local noundef i32 @"?test_catch@@YAHXZ"()
// MODERN-IR-SAME:  personality ptr @__CxxFrameHandler3

// MODERN-ASM-LABEL: "L__ehtable$?test_catch@@YAHXZ":
// MODERN-ASM-NEXT:  .long 429065506 # MagicNumber
// MODERN-ASM:       .long 0 # ESTypeList
// MODERN-ASM-NEXT:  .long 1 # EHFlags
// MODERN-ASM-LABEL: "___ehhandler$?test_catch@@YAHXZ":
// MODERN-ASM:       jmp ___CxxFrameHandler3
