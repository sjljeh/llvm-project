// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions -std=c++17 -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple i686-pc-windows-msvc -fms-extensions -std=c++17 -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple aarch64-pc-windows-msvc -fms-extensions -std=c++17 -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple thumbv7-pc-windows-msvc -fms-extensions -std=c++17 -emit-llvm -o - | FileCheck %s

// Verify that CaptureFinder only visits LambdaExpr capture initializers and
// does not descend into the lambda body (whose parameters and locals belong to
// the lambda's operator(), not the enclosing function).

void use(int);

void lambda_in_finally(int x) {
  int y = x + 1;
  __try {
    use(x);
  } __finally {
    auto fn = [x, &y, z = x + 2](int param) {
      int inner_local = param + x + y + z;
      return inner_local;
    };
    use(fn(3));
  }
}

// CHECK-LABEL: define dso_local {{.*}}void @"?lambda_in_finally@@YAXH@Z"(
// CHECK:       call void (...) @llvm.localescape(ptr %x.addr, ptr %y)
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@lambda_in_finally@@"(
// CHECK:       call ptr @llvm.localrecover(ptr @"?lambda_in_finally@@YAXH@Z", ptr %frame_pointer, i32 0)
// CHECK:       call ptr @llvm.localrecover(ptr @"?lambda_in_finally@@YAXH@Z", ptr %frame_pointer, i32 1)
// CHECK-NOT:   localrecover({{.*}}param
// CHECK-NOT:   localrecover({{.*}}inner_local

void lambda_in_filter(int x) {
  __try {
    use(x);
  } __except (([x](int p) { int k = p + x; return k; })(1)) {
    use(x);
  }
}

// CHECK-LABEL: define dso_local {{.*}}void @"?lambda_in_filter@@YAXH@Z"(
// CHECK:       call void (...) @llvm.localescape(ptr %x.addr{{.*}})
// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@lambda_in_filter@@"(
// CHECK:       call ptr @llvm.localrecover(ptr @"?lambda_in_filter@@YAXH@Z", ptr %{{.*}}, i32 0)

struct Widget {
  int base;
  int member_lambda_in_finally(int a) {
    int out = 0;
    __try {
      use(a);
    } __finally {
      auto fn = [this, &out](int d) {
        int tmp = base + d;
        out += tmp;
      };
      fn(a);
    }
    return out;
  }
};

int call_widget(Widget *w, int a) {
  return w->member_lambda_in_finally(a);
}

// CHECK-LABEL: define linkonce_odr dso_local {{.*}}i32 @"?member_lambda_in_finally@Widget@@Q{{(EAA|AE|AA)}}HH@Z"(
// CHECK:       call void (...) @llvm.localescape(ptr %this.addr, ptr %out, ptr %a.addr)
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@member_lambda_in_finally@Widget@@"(
// CHECK:       call ptr @llvm.localrecover(ptr @"?member_lambda_in_finally@Widget@@Q{{(EAA|AE|AA)}}HH@Z", ptr %frame_pointer, i32 0)
// CHECK:       call ptr @llvm.localrecover(ptr @"?member_lambda_in_finally@Widget@@Q{{(EAA|AE|AA)}}HH@Z", ptr %frame_pointer, i32 1)
// CHECK:       call ptr @llvm.localrecover(ptr @"?member_lambda_in_finally@Widget@@Q{{(EAA|AE|AA)}}HH@Z", ptr %frame_pointer, i32 2)
