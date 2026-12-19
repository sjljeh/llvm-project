// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=WIN64
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=WIN64
// RUN: %clang_cc1 -triple thumbv7-pc-windows-msvc -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM32
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fcxx-exceptions -fexceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=X86

// Overaligned WinEH catch-by-value objects (align > 16 on x64/ARM64, align > 8
// on ARM32) cannot be placed directly in the unrealigned EstablisherFrame
// catch slot. Catch by const volatile reference (adjectives |= 11) into a
// pointer-sized catch.ptr slot and copy/construct into a genuinely aligned
// local alloca in the dynamically realigned parent frame.

struct alignas(16) Align16 {
  long long v[2];
};

struct alignas(32) Trivial32 {
  long long v[4];
};

struct alignas(32) NonTrivial32 {
  long long v[4];
  NonTrivial32(const NonTrivial32 &);
  ~NonTrivial32();
};

void may_throw();
void use16(Align16 *);
void use32(Trivial32 *);
void useNT32(NonTrivial32 *);

// Align16 stays a direct by-value catch on x64/ARM64 (<= 16B) and x86-32,
// but uses the reference+copy lowering on ARM32 (> 8B).
void catch_align16() {
  try {
    may_throw();
  } catch (Align16 e) {
    use16(&e);
  }
}

// WIN64-LABEL: define dso_local void @"?catch_align16@@YAXXZ"()
// WIN64: %e = alloca %struct.Align16, align 16
// WIN64: catchpad within %{{.*}} [ptr @"??_R0?AUAlign16@@@8", i32 0, ptr %e]
//
// ARM32-LABEL: define dso_local arm_aapcs_vfpcc void @"?catch_align16@@YAXXZ"()
// ARM32: %e = alloca %struct.Align16, align 16
// ARM32: %catch.ptr = alloca ptr, align 4
// ARM32: catchpad within %{{.*}} [ptr @"??_R0?AUAlign16@@@8", i32 11, ptr %catch.ptr]
// ARM32: %[[SRC:.*]] = load ptr, ptr %catch.ptr, align 4
// ARM32: call void @llvm.memcpy.p0.p0.i32(ptr align 16 %e, ptr align 8 %[[SRC]], i32 16, i1 false)
//
// X86-LABEL: define dso_local void @"?catch_align16@@YAXXZ"()
// X86: %e = alloca %struct.Align16, align 16
// X86: catchpad within %{{.*}} [ptr @"??_R0?AUAlign16@@@8", i32 0, ptr %e]

// Trivial alignas(32): reference catch + memcpy on x64/ARM64/ARM32; unchanged on x86-32.
void catch_trivial32() {
  try {
    may_throw();
  } catch (Trivial32 e) {
    use32(&e);
  }
}

// WIN64-LABEL: define dso_local void @"?catch_trivial32@@YAXXZ"()
// WIN64: %e = alloca %struct.Trivial32, align 32
// WIN64: %catch.ptr = alloca ptr, align 8
// WIN64: catchpad within %{{.*}} [ptr @"??_R0?AUTrivial32@@@8", i32 11, ptr %catch.ptr]
// WIN64: %[[SRC32:.*]] = load ptr, ptr %catch.ptr, align 8
// WIN64: call void @llvm.memcpy.p0.p0.i64(ptr align 32 %e, ptr align 16 %[[SRC32]], i64 32, i1 false)
//
// X86-LABEL: define dso_local void @"?catch_trivial32@@YAXXZ"()
// X86: %e = alloca %struct.Trivial32, align 32
// X86: catchpad within %{{.*}} [ptr @"??_R0?AUTrivial32@@@8", i32 0, ptr %e]

// Non-trivial alignas(32): reference catch + copy-ctor inside terminate scope + dtor cleanup.
void catch_nontrivial32() {
  try {
    may_throw();
  } catch (NonTrivial32 e) {
    useNT32(&e);
  }
}

// WIN64-LABEL: define dso_local void @"?catch_nontrivial32@@YAXXZ"()
// WIN64: %e = alloca %struct.NonTrivial32, align 32
// WIN64: %catch.ptr = alloca ptr, align 8
// WIN64: %[[CP:.*]] = catchpad within %{{.*}} [ptr @"??_R0?AUNonTrivial32@@@8", i32 11, ptr %catch.ptr]
// WIN64: %[[SRCNT:.*]] = load ptr, ptr %catch.ptr, align 8
// WIN64: invoke noundef ptr @"??0NonTrivial32@@QEAA@AEBU0@@Z"(ptr noundef nonnull align 32 dereferenceable(32) %e, ptr noundef nonnull align 32 dereferenceable(32) %[[SRCNT]]) [ "funclet"(token %[[CP]]) ]
// WIN64:   to label %{{.*}} unwind label %[[TERM:terminate.*]]
// WIN64: [[TERM]]:
// WIN64: cleanuppad within %[[CP]] []
// WIN64: call void @"?terminate@@YAXXZ"()

// Overaligned pointer / member-pointer catch-by-value must NOT OR HT_IsConst
// (1) or HT_IsVolatile (2) into HandlerType::adjectives (those encode pointee
// cv-qualifiers). Instead catch by value into a naturally-aligned temp slot
// with unmodified flags and copy into the overaligned local.
typedef int * __attribute__((aligned(32))) OverPtr;
typedef const int * __attribute__((aligned(32))) OverConstPtr;
void usePtr(OverPtr *);
void useConstPtr(OverConstPtr *);

void catch_overaligned_ptr() {
  try {
    may_throw();
  } catch (OverPtr p) {
    usePtr(&p);
  } catch (OverConstPtr cp) {
    useConstPtr(&cp);
  }
}

// WIN64-LABEL: define dso_local void @"?catch_overaligned_ptr@@YAXXZ"()
// WIN64: %p = alloca ptr, align 32
// WIN64: %[[CTEMP1:catch\.temp[0-9]*]] = alloca ptr, align 16
// WIN64: catchpad within %{{.*}} [ptr @"??_R0PEAH@8", i32 0, ptr %[[CTEMP1]]]
// WIN64: %[[PVAL:.*]] = load ptr, ptr %[[CTEMP1]], align 16
// WIN64: store ptr %[[PVAL]], ptr %p, align 32
// WIN64: catchpad within %{{.*}} [ptr @"??_R0PEAH@8", i32 1, ptr %{{catch\.temp[0-9]*}}]
//
// ARM32-LABEL: define dso_local arm_aapcs_vfpcc void @"?catch_overaligned_ptr@@YAXXZ"()
// ARM32: catchpad within %{{.*}} [ptr @"??_R0PAH@8", i32 0, ptr %{{catch\.temp[0-9]*}}]
// ARM32: catchpad within %{{.*}} [ptr @"??_R0PAH@8", i32 1, ptr %{{catch\.temp[0-9]*}}]
