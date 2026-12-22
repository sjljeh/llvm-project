// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -O2 -relaxed-alignment -emit-llvm %s -o - | FileCheck %s --check-prefix=RELAXED
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=STRICT

#include <stdint.h>

struct LDR_ENTRY {
  uint64_t Count;
  void *Entries[1];
};

struct __declspec(align(16)) S16 {
  uint64_t a, b;
};

struct Foo {
  uint64_t x;
  __declspec(noinline) int check_this_noderef() {
    return ((uintptr_t)this & 7) != 0;
  }
  __declspec(noinline) int check_this_deref(uint64_t *out) {
    *out = x;
    return ((uintptr_t)this & 7) != 0;
  }
};

// Exact ReactOS MiDereferenceImports tagged-pointer pattern:
// Dereferencing ImportList->Count before testing ((uintptr_t)ImportList & 1)
// must NOT fold away the tag check under -relaxed-alignment.
// RELAXED-LABEL: define dso_local {{.*}}ptr @"?reactos_tagged@@YAPEAXPEAULDR_ENTRY@@@Z"(
// RELAXED: and i64 %{{.*}}, 1
// RELAXED: and i64 %{{.*}}, -2
// STRICT-LABEL: define dso_local {{.*}}ptr @"?reactos_tagged@@YAPEAXPEAULDR_ENTRY@@@Z"(
// STRICT-NOT: and i64 %{{.*}}, 1
extern "C++" void *reactos_tagged(LDR_ENTRY *ImportList) {
  if (!ImportList || ImportList->Count == 0)
    return nullptr;
  if ((uintptr_t)ImportList & 1)
    return (void *)((uintptr_t)ImportList & ~(uintptr_t)1);
  return ImportList->Entries[0];
}

// C++ reference parameter without dereference must not get align N or fold & 7.
// RELAXED-LABEL: define dso_local {{.*}}i32 @"?ref_noderef@@YAHAEA_K@Z"(ptr {{.*}}%r)
// RELAXED-NOT: align 8
// RELAXED: and i64 %{{.*}}, 7
// STRICT-LABEL: define dso_local {{.*}}i32 @"?ref_noderef@@YAHAEA_K@Z"(ptr {{.*}}align 8{{.*}}%r)
// STRICT: ret i32 0
int ref_noderef(uint64_t &r) {
  return ((uintptr_t)&r & 7) != 0;
}

// C++ reference member load must not attach !align metadata or fold & 7.
struct RefHolder {
  uint64_t &ref;
};
// RELAXED-LABEL: define dso_local {{.*}}i32 @"?ref_member@@YAHAEAURefHolder@@@Z"(
// RELAXED-NOT: !align
// RELAXED: and i64 %{{.*}}, 7
// STRICT-LABEL: define dso_local {{.*}}i32 @"?ref_member@@YAHAEAURefHolder@@@Z"(
// STRICT: ret i32 0
int ref_member(RefHolder &h) {
  return ((uintptr_t)&h.ref & 7) != 0;
}

// C++ this pointer must not get align N or fold & 7.
// RELAXED-LABEL: define {{.*}}i32 @"?check_this_noderef@Foo@@QEAAHXZ"(ptr noundef nonnull dereferenceable(8) %this)
// RELAXED: and i64 %{{.*}}, 7
// RELAXED-LABEL: define {{.*}}i32 @"?check_this_deref@Foo@@QEAAHPEA_K@Z"(ptr noundef nonnull dereferenceable(8) %this,
// RELAXED: and i64 %{{.*}}, 7
// STRICT-LABEL: define {{.*}}i32 @"?check_this_noderef@Foo@@QEAAHXZ"(ptr {{.*}}align 8{{.*}}%this)
// STRICT: ret i32 0
// STRICT-LABEL: define {{.*}}i32 @"?check_this_deref@Foo@@QEAAHPEA_K@Z"(ptr {{.*}}align 8{{.*}}%this,
// STRICT: ret i32 0
int call_foo(Foo *f, uint64_t *o) {
  return f->check_this_noderef() + f->check_this_deref(o);
}

// memcpy on __declspec(align(16)) indirect pointers must use align 1 under
// -relaxed-alignment (matching MSVC movups), not align 16 (movaps).
// RELAXED-LABEL: define dso_local void @"?memcpy_s16@@YAXPEAUS16@@PEBU1@@Z"(
// RELAXED: call void @llvm.memcpy.p0.p0.i64(ptr noundef nonnull align 1 dereferenceable(16) %dst, ptr noundef nonnull align 1 dereferenceable(16) %src, i64 16, i1 false)
// STRICT-LABEL: define dso_local void @"?memcpy_s16@@YAXPEAUS16@@PEBU1@@Z"(
// STRICT: call void @llvm.memcpy.p0.p0.i64(ptr noundef nonnull align 16 dereferenceable(16) %dst, ptr noundef nonnull align 16 dereferenceable(16) %src, i64 16, i1 false)
void memcpy_s16(S16 *dst, const S16 *src) {
  __builtin_memcpy(dst, src, sizeof(S16));
}

// RELAXED: attributes #{{[0-9]+}} = { {{.*}}"relaxed-alignment"{{.*}} }
