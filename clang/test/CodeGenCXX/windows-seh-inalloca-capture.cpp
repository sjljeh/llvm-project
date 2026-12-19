// RUN: %clang_cc1 %s -triple i686-pc-windows-msvc -fms-extensions -std=c++17 -emit-llvm -o - | FileCheck %s --check-prefix=X86
// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions -std=c++17 -emit-llvm -o - | FileCheck %s --check-prefix=X64
// RUN: %clang_cc1 %s -triple aarch64-pc-windows-msvc -fms-extensions -std=c++17 -emit-llvm -o - | FileCheck %s --check-prefix=X64
// RUN: %clang_cc1 %s -triple thumbv7-pc-windows-msvc -fms-extensions -std=c++17 -emit-llvm -o - | FileCheck %s --check-prefix=ARM

// Verify that non-trivial by-value parameters (inalloca GEP on x86-32, indirect
// Argument pointers on x64/AArch64/ARM32) and over-aligned by-value parameters
// (indirect load from inalloca on x86-32) can be captured by __finally, nested
// __finally, and __except filters without asserting in llvm.localescape.

void use(int);

struct NonTrivial {
  int a, b;
  NonTrivial(int x, int y) : a(x), b(y) {}
  NonTrivial(const NonTrivial &o) : a(o.a), b(o.b) {}
  ~NonTrivial() { use(a); }
};

struct alignas(16) AlignedNonTrivial {
  int a, b, c, d;
  AlignedNonTrivial(int x) : a(x), b(x), c(x), d(x) {}
  AlignedNonTrivial(const AlignedNonTrivial &o) : a(o.a), b(o.b), c(o.c), d(o.d) {}
  ~AlignedNonTrivial() { use(a); }
};

int capture_inalloca_finally(NonTrivial nt, AlignedNonTrivial ant) {
  int sum = 0;
  __try {
    sum += nt.a;
  } __finally {
    sum += nt.b + ant.a;
    __try {
      use(sum);
    } __finally {
      sum += nt.a + ant.b;
    }
  }
  return sum;
}

// On x86-32, nt is a GEP into the inalloca argmem and ant is loaded from the
// inalloca argmem; both pointers must be spilled into static entry-block
// allocas before being passed to llvm.localescape.
// X86-LABEL: define dso_local noundef i32 @"?capture_inalloca_finally@@YAHUNonTrivial@@UAlignedNonTrivial@@@Z"(ptr inalloca(<{ %struct.NonTrivial, ptr }>) align 4 %0)
// X86:       %[[NT_SPILL:[^ ]*\.spill]] = alloca ptr, align 4
// X86:       %[[ANT_SPILL:[^ ]*\.spill]] = alloca ptr, align 4
// X86:       call void (...) @llvm.localescape(ptr %sum, ptr %[[NT_SPILL]], ptr %[[ANT_SPILL]])
// X86:       store ptr %0, ptr %[[NT_SPILL]], align 4
// X86:       %[[ANT_PTR:[^ ]+]] = load ptr, ptr %{{.+}}, align 4
// X86-NEXT:  store ptr %[[ANT_PTR]], ptr %[[ANT_SPILL]], align 4
// X86-LABEL: define internal void @"?fin$0@0@capture_inalloca_finally@@"(
// X86:       %[[REC_NT_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?capture_inalloca_finally@@YAHUNonTrivial@@UAlignedNonTrivial@@@Z", ptr %frame_pointer, i32 1)
// X86:       %[[REC_NT:.*]] = load ptr, ptr %[[REC_NT_SLOT]], align 4
// X86:       %[[REC_ANT_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?capture_inalloca_finally@@YAHUNonTrivial@@UAlignedNonTrivial@@@Z", ptr %frame_pointer, i32 2)
// X86:       %[[REC_ANT:.*]] = load ptr, ptr %[[REC_ANT_SLOT]], align 4
// X86-LABEL: define internal void @"?fin$1@0@capture_inalloca_finally@@"(
// X86:       %[[NEST_NT_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?capture_inalloca_finally@@YAHUNonTrivial@@UAlignedNonTrivial@@@Z", ptr %{{.+}}, i32 1)
// X86:       load ptr, ptr %[[NEST_NT_SLOT]], align 4
// X86:       %[[NEST_ANT_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?capture_inalloca_finally@@YAHUNonTrivial@@UAlignedNonTrivial@@@Z", ptr %{{.+}}, i32 2)
// X86:       load ptr, ptr %[[NEST_ANT_SLOT]], align 4

// On x64/AArch64, indirect non-trivial params are Argument pointers spilled
// into static allocas and recovered via localrecover + load.
// X64-LABEL: define dso_local noundef i32 @"?capture_inalloca_finally@@YAHUNonTrivial@@UAlignedNonTrivial@@@Z"(
// X64:       alloca ptr, align 8
// X64:       alloca ptr, align 8
// X64:       call void (...) @llvm.localescape(
// X64-LABEL: define internal void @"?fin$0@0@capture_inalloca_finally@@"(
// X64:       call ptr @llvm.localrecover(
// X64:       load ptr, ptr
// X64-LABEL: define internal void @"?fin$1@0@capture_inalloca_finally@@"(
// X64:       call ptr @llvm.localrecover(
// X64:       load ptr, ptr

// ARM-LABEL: define dso_local {{.*}}i32 @"?capture_inalloca_finally@@YAHUNonTrivial@@UAlignedNonTrivial@@@Z"(
// ARM:       call void (...) @llvm.localescape(
// ARM-LABEL: define internal {{.*}}void @"?fin$0@0@capture_inalloca_finally@@"(
// ARM:       call ptr @llvm.localrecover(

int capture_inalloca_filter(NonTrivial nt) {
  __try {
    use(nt.a);
  } __except (nt.b == 5 ? 1 : 0) {
    return nt.a;
  }
  return 0;
}

// X86-LABEL: define dso_local noundef i32 @"?capture_inalloca_filter@@YAHUNonTrivial@@@Z"(
// X86:       %[[F_SPILL:[^ ]*\.spill]] = alloca ptr, align 4
// X86:       call void (...) @llvm.localescape(ptr %[[F_SPILL]]{{.*}})
// X86:       store ptr %0, ptr %[[F_SPILL]], align 4
// X86-LABEL: define internal noundef i32 @"?filt$0@0@capture_inalloca_filter@@"()
// X86:       %[[F_REC:.*]] = call ptr @llvm.localrecover(ptr @"?capture_inalloca_filter@@YAHUNonTrivial@@@Z", ptr %{{.+}}, i32 0)
// X86:       load ptr, ptr %[[F_REC]], align 4
