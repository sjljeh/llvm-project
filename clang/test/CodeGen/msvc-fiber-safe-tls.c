// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -ffiber-safe-tls -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=IR-GT
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=IR-NOGT

__declspec(thread) int tls_var;
void external_call(void);

// IR-GT: define dso_local i32 @foo() local_unnamed_addr #[[ATTR:[0-9]+]]
// IR-GT: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @tls_var)
// IR-GT: call void @external_call()
// IR-GT: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @tls_var)

// IR-NOGT-LABEL: define dso_local i32 @foo()
// IR-NOGT: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @tls_var)
// IR-NOGT: call void @external_call()
// IR-NOGT-NOT: @llvm.threadlocal.address.p0
// IR-NOGT: ret i32
int foo(void) {
  int a = tls_var;
  external_call();
  int b = tls_var;
  return a + b;
}

// IR-GT-LABEL: define dso_local i32 @loop_tls(i32 noundef %n)
// IR-GT: br i1 {{.*}}, label %for.body, label %for.cond.cleanup
// IR-GT: for.body:
// IR-GT: call void @external_call()
// IR-GT: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @tls_var)
// IR-GT: attributes #[[ATTR]] = { {{.*}}"fiber-safe-tls"{{.*}} }
int loop_tls(int n) {
  int s = 0;
  for (int i = 0; i < n; ++i) {
    external_call();
    s += tls_var;
  }
  return s;
}
