// RUN: %clang_cc1 -triple x86_64-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s

// Verify that CXXABIThisDecl is propagated into outlined SEH helpers so nested
// __finally blocks and __except filters inside __finally can capture 'this' and
// lambda captures without crashing.

struct S {
  int x;
  void nested_finally() {
    __try {
    } __finally {
      __try {
      } __finally {
        x = 1;
      }
    }
  }

  void lambda_nested_finally() {
    int local = 2;
    auto fn = [this, &local]() {
      __try {
      } __finally {
        __try {
        } __finally {
          x += local;
        }
      }
    };
    fn();
  }
};

void call_it(S *s) {
  s->nested_finally();
  s->lambda_nested_finally();
}

// CHECK-LABEL: define {{.*}} @"?fin$1@0@nested_finally@S@@"
// CHECK:       call ptr @llvm.localrecover(ptr @"?nested_finally@S@@{{.*}}"
// CHECK:       store i32 1, ptr
// CHECK-LABEL: define {{.*}} @"?fin$1@0@?R<lambda_1>@?0??lambda_nested_finally@S@@{{.*}}"
// CHECK:       call ptr @llvm.localrecover(ptr @"??R<lambda_1>@?0??lambda_nested_finally@S@@{{.*}}"
