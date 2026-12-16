// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.33 -fcxx-exceptions -fexceptions \
// RUN:   -fno-ms-cxx-eh4 -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=FH3-IR
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.33 -fcxx-exceptions -fexceptions \
// RUN:   -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=FH3-IR
// RUN: %clang_cc1 -triple thumbv7-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.33 -fcxx-exceptions -fexceptions \
// RUN:   -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=ARM-FH3
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.33 -fcxx-exceptions -fexceptions \
// RUN:   -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=X86-FH3
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.00 -fcxx-exceptions -fexceptions \
// RUN:   -fno-ms-cxx-eh4 -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=LEGACY
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.00 -fcxx-exceptions -fexceptions \
// RUN:   -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=LEGACY

extern void may_throw();

struct Guard {
  Guard() noexcept;
  ~Guard();
};

void pure_noexcept() noexcept { may_throw(); }
void empty_noexcept() noexcept {}
__declspec(nothrow) void declspec_nothrow() { may_throw(); }

void noexcept_try_raii() noexcept {
  Guard outer;
  try {
    Guard inner;
    may_throw();
  } catch (...) {
  }
}

// Win64 (x86_64 and aarch64) FH3 uses FuncInfo3::EHFlags |= 4 (NoExcept)
// metadata via "msvc-cxx-eh-noexcept" instead of a terminate cleanuppad.
// FH3-IR-LABEL: define dso_local void @"?pure_noexcept@@YAXXZ"()
// FH3-IR-SAME: #[[NOEXCEPT:[0-9]+]] personality ptr @__CxxFrameHandler3
// FH3-IR-NOT: invoke
// FH3-IR-NOT: cleanuppad
// FH3-IR: notail call void @"?may_throw@@YAXXZ"()
// FH3-IR-NOT: __std_terminate
// FH3-IR: ret void

// FH3-IR-LABEL: define dso_local void @"?empty_noexcept@@YAXXZ"()
// FH3-IR-NOT: personality
// FH3-IR-NEXT: entry:
// FH3-IR-NEXT: ret void

// __declspec(nothrow) is an optimization hint on Microsoft ABI (no handler or
// terminate cleanuppad, matching MSVC cl.exe).
// FH3-IR-LABEL: define dso_local void @"?declspec_nothrow@@YAXXZ"()
// FH3-IR-NOT: personality
// FH3-IR: call void @"?may_throw@@YAXXZ"()
// FH3-IR-NOT: __std_terminate
// FH3-IR: ret void

// Inside try within a noexcept function, inner Guard unwinds while outer does not.
// FH3-IR-LABEL: define dso_local void @"?noexcept_try_raii@@YAXXZ"()
// FH3-IR-SAME: personality ptr @__CxxFrameHandler3
// FH3-IR: invoke void @"?may_throw@@YAXXZ"()
// FH3-IR: cleanuppad within none []
// FH3-IR: call void @"??1Guard@@QEAA@XZ"(ptr {{.*}}%inner)
// FH3-IR: catchswitch within none
// FH3-IR-NOT: cleanuppad
// FH3-IR: call void @"??1Guard@@QEAA@XZ"(ptr {{.*}}%outer)
// FH3-IR: ret void

// FH3-IR: attributes #[[NOEXCEPT]] = { {{.*}}nounwind{{.*}}"msvc-cxx-eh-noexcept"

// 32-bit x86 MSVC 2017+ (19.10+) also uses FuncInfo3::EHFlags |= 4 (NoExcept)
// metadata via "msvc-cxx-eh-noexcept" instead of a terminate cleanuppad.
// X86-FH3-LABEL: define dso_local void @"?pure_noexcept@@YAXXZ"()
// X86-FH3-SAME: #[[X86_NOEXCEPT:[0-9]+]] personality ptr @__CxxFrameHandler3
// X86-FH3-NOT: invoke
// X86-FH3-NOT: cleanuppad
// X86-FH3: notail call void @"?may_throw@@YAXXZ"()
// X86-FH3-NOT: __std_terminate
// X86-FH3: ret void
// X86-FH3-LABEL: define dso_local void @"?declspec_nothrow@@YAXXZ"()
// X86-FH3-NOT: personality
// X86-FH3: call void @"?may_throw@@YAXXZ"()
// X86-FH3-NOT: __std_terminate
// X86-FH3: ret void
// X86-FH3: attributes #[[X86_NOEXCEPT]] = { {{.*}}nounwind{{.*}}"msvc-cxx-eh-noexcept"

// MSVC 2015 (19.00) keeps legacy terminate cleanuppads.
// LEGACY-LABEL: define dso_local void @"?pure_noexcept@@YAXXZ"()
// LEGACY-SAME: personality ptr @__CxxFrameHandler3
// LEGACY: invoke void @"?may_throw@@YAXXZ"()
// LEGACY: cleanuppad within none []
// LEGACY: call void @__std_terminate()
// LEGACY-NOT: "msvc-cxx-eh-noexcept"

// Windows ARM32 FH3 also uses "msvc-cxx-eh-noexcept" metadata.
// ARM-FH3-LABEL: define dso_local arm_aapcs_vfpcc void @"?pure_noexcept@@YAXXZ"()
// ARM-FH3-SAME: #[[ARM_NOEXCEPT:[0-9]+]] personality ptr @__CxxFrameHandler3
// ARM-FH3-NOT: invoke
// ARM-FH3-NOT: cleanuppad
// ARM-FH3: notail call arm_aapcs_vfpcc void @"?may_throw@@YAXXZ"()
// ARM-FH3-NOT: __std_terminate
// ARM-FH3: ret void
// ARM-FH3: attributes #[[ARM_NOEXCEPT]] = { {{.*}}nounwind{{.*}}"msvc-cxx-eh-noexcept"
