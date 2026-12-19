// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -Wno-jump-seh-finally -emit-llvm -O1 -disable-llvm-passes -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 %s -triple i686-pc-windows-msvc -fms-extensions \
// RUN:   -Wno-jump-seh-finally -emit-llvm -O1 -disable-llvm-passes -o - \
// RUN:   | FileCheck %s --check-prefix=X86

struct Pair {
  int first;
  int second;
};

Pair return_pair(int value) {
  __try {
    ++value;
  } __finally {
    if (value == 2)
      return {7, 8};
  }
  return {3, 4};
}

// CHECK-LABEL: define dso_local i64 @"?return_pair@@YA?AUPair@@H@Z"(
// CHECK: invoke void @"?fin$0@0@return_pair@@"(
// CHECK: switch i32 %{{.+}}, label %{{.+}} [
// CHECK-NEXT: i32 1, label %[[RETURN:.+]]
// CHECK: [[RETURN]]:
// CHECK: br label %[[RETURN_BLOCK:.+]]
// CHECK: [[RETURN_BLOCK]]:
// CHECK: load i64, ptr %{{.+}}
// CHECK-NEXT: ret i64

// CHECK-LABEL: define internal void @"?fin$0@0@return_pair@@"(
// CHECK: getelementptr inbounds nuw i8, ptr %{{.+}}, i64 0
// CHECK: store i32 7, ptr %{{.+}}
// CHECK: getelementptr inbounds nuw i8, ptr %{{.+}}, i64 4
// CHECK: store i32 8, ptr %{{.+}}
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void

// X86-LABEL: define dso_local i64 @"?return_pair@@YA?AUPair@@H@Z"(
// X86: invoke void @"?fin$0@0@return_pair@@"(
// X86: switch i32 %{{.+}}, label %{{.+}} [
// X86-NEXT: i32 1, label %{{.+}}

struct Big64 {
  unsigned long long v[8];
};

Big64 return_local_big64(int cond) {
  __try {
  } __finally {
    if (cond) {
      Big64 local = {1, 2, 3, 4, 5, 6, 7, 8};
      return local;
    }
  }
  Big64 fallback = {};
  return fallback;
}

// CHECK-LABEL: define dso_local void @"?return_local_big64@@YA?AUBig64@@H@Z"(
// CHECK-LABEL: define internal void @"?fin$0@0@return_local_big64@@"(
// CHECK: %local = alloca %struct.Big64, align 8
// CHECK: %agg.result = load ptr, ptr %{{.+}}
// CHECK: call void @llvm.memcpy.p0.p0.i64(ptr align 8 %agg.result, ptr align 8 %local, i64 64, i1 false)
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: ret void

// X86-LABEL: define dso_local void @"?return_local_big64@@YA?AUBig64@@H@Z"(
// X86-LABEL: define internal void @"?fin$0@0@return_local_big64@@"(
// X86: %local = alloca %struct.Big64, align 8
// X86: %agg.result = load ptr, ptr %{{.+}}
// X86: call void @llvm.memcpy.p0.p0.i32(ptr align 8 %agg.result, ptr align 8 %local, i32 64, i1 false)
// X86: store i32 1, ptr %{{.+}}
// X86: ret void

struct NonTrivial {
  int v;
  NonTrivial(int x);
  NonTrivial(const NonTrivial &o);
  ~NonTrivial();
};

NonTrivial return_local_nontrivial(int cond) {
  __try {
  } __finally {
    if (cond) {
      NonTrivial local(42);
      return local;
    }
  }
  NonTrivial fallback(1);
  return fallback;
}

// CHECK-LABEL: define dso_local void @"?return_local_nontrivial@@YA?AUNonTrivial@@H@Z"(
// CHECK-LABEL: define internal void @"?fin$0@0@return_local_nontrivial@@"(
// CHECK: %local = alloca %struct.NonTrivial, align 4
// CHECK: %agg.result = load ptr, ptr %{{.+}}
// CHECK: call noundef ptr @"??0NonTrivial@@QEAA@H@Z"(ptr {{.*}}%local, i32 noundef 42)
// CHECK: {{call|invoke}} noundef ptr @"??0NonTrivial@@QEAA@AEBU0@@Z"(ptr {{.*}}%agg.result, ptr {{.*}}%local)
// CHECK: store i32 1, ptr %{{.+}}
// CHECK: call void @"??1NonTrivial@@QEAA@XZ"(ptr {{.*}}%local)
// CHECK: ret void

// X86-LABEL: define dso_local void @"?return_local_nontrivial@@YA?AUNonTrivial@@H@Z"(
// X86-LABEL: define internal void @"?fin$0@0@return_local_nontrivial@@"(
// X86: %local = alloca %struct.NonTrivial, align 4
// X86: %agg.result = load ptr, ptr %{{.+}}
// X86: call x86_thiscallcc noundef ptr @"??0NonTrivial@@QAE@H@Z"(ptr {{.*}}%local, i32 noundef 42)
// X86: {{call|invoke}} x86_thiscallcc noundef ptr @"??0NonTrivial@@QAE@ABU0@@Z"(ptr {{.*}}%agg.result, ptr {{.*}}%local)
// X86: store i32 1, ptr %{{.+}}
// X86: call x86_thiscallcc void @"??1NonTrivial@@QAE@XZ"(ptr {{.*}}%local)
// X86: ret void

NonTrivial forward_goto_out_of_finally_with_dtor(int cond) {
  NonTrivial guard(10);
  __try {
    if (cond)
      return guard;
  } __finally {
    if (cond)
      goto escape;
  }
escape:
  return NonTrivial(50);
}

// Verify forward goto out of __finally inside a scope with an enclosing C++
// destructor does not thread back into the __finally cleanup entry.
// CHECK-LABEL: define dso_local void @"?forward_goto_out_of_finally_with_dtor@@YA?AUNonTrivial@@H@Z"(
// CHECK: invoke void @"?fin$0@0@forward_goto_out_of_finally_with_dtor@@"(
// CHECK: switch i32 %{{.+}}, label %{{.+}} [
// CHECK-NEXT: i32 1, label %[[ESC_CASE:.+]]
// CHECK: [[ESC_CASE]]:
// CHECK: load {{(volatile )?}}i1, ptr %seh.finally.retval.active
// CHECK: invoke void @"??1NonTrivial@@QEAA@XZ"(ptr {{.*}}%agg.result)
// CHECK: br label %escape
// CHECK: escape:
// CHECK: {{call|invoke}} noundef ptr @"??0NonTrivial@@QEAA@H@Z"(ptr {{.*}}, i32 noundef 50)
// CHECK: call void @"??1NonTrivial@@QEAA@XZ"(ptr {{.*}}%guard)
// CHECK: ret void
