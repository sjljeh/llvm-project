// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple i386-pc-windows-msvc -fms-extensions -fms-compatibility -emit-llvm -o - | FileCheck %s

void side(int);

int page_seh(int *p);
#pragma alloc_text("PAGE", page_seh)
int page_seh(int *p) {
  int r = 0;
  __try {
    __try {
      r = *p;
    } __finally {
      side(r);
    }
  } __except (_exception_code() == 1 ? 1 : 0) {
    r = -1;
  }
  return r;
}

#pragma section("INITD", read, execute, discard)
__declspec(code_seg("INITD")) int initd_seh(int *p) {
  int r = 0;
  __try {
    r = *p;
  } __finally {
    side(r);
  }
  return r;
}

int subsec_seh(int *p);
#pragma alloc_text("PAGE$a", subsec_seh)
int subsec_seh(int *p) {
  int r = 0;
  __try {
    r = *p;
  } __except (_exception_code() == 1 ? 1 : 0) {
    r = -2;
  }
  return r;
}

int default_seh(int *p) {
  int r = 0;
  __try {
    r = *p;
  } __finally {
    side(r);
  }
  return r;
}

// Forward-declared and called before definition with #pragma alloc_text.
int fwd_called_alloc_text(int *p);
int fwd_called_code_seg(int *p);
int caller_before_def(int *p) {
  return fwd_called_alloc_text(p) + fwd_called_code_seg(p);
}
#pragma alloc_text("PAGE", fwd_called_alloc_text)
int fwd_called_alloc_text(int *p) {
  int r = 0;
  __try {
    __try {
      r = *p;
    } __finally {
      side(r);
    }
  } __except (_exception_code() == 1 ? 1 : 0) {
    r = -3;
  }
  return r;
}

#pragma code_seg("PAGE")
int fwd_called_code_seg(int *p) {
  int r = 0;
  __try {
    r = *p;
  } __finally {
    side(r);
  }
  return r;
}
#pragma code_seg()

// CHECK-DAG: define dso_local i32 @page_seh({{.*}}) #{{[0-9]+}} section "PAGE"
// CHECK-DAG: define internal void @"?fin$0@0@page_seh@@"({{.*}}) #{{[0-9]+}} section "PAGE$x"
// CHECK-DAG: define internal i32 @"?filt$0@0@page_seh@@"({{.*}}) #{{[0-9]+}} section "PAGE$x"
// CHECK-DAG: define dso_local i32 @initd_seh({{.*}}) #[[INITD_ATTR:[0-9]+]] section "INITD"
// CHECK-DAG: define internal void @"?fin$0@0@initd_seh@@"({{.*}}) #[[INITD_HELP_ATTR:[0-9]+]] section "INITD$x"
// CHECK-DAG: define dso_local i32 @subsec_seh({{.*}}) #{{[0-9]+}} section "PAGE$a"
// CHECK-DAG: define internal i32 @"?filt$0@0@subsec_seh@@"({{.*}}) #{{[0-9]+}} section "PAGE$x"
// CHECK-DAG: define dso_local i32 @default_seh({{.*}}) #{{[0-9]+}} personality
// CHECK-DAG: define internal void @"?fin$0@0@default_seh@@"({{.*}}) #{{[0-9]+}} {
// CHECK-DAG: define dso_local i32 @fwd_called_alloc_text({{.*}}) #{{[0-9]+}} section "PAGE"
// CHECK-DAG: define internal void @"?fin$0@0@fwd_called_alloc_text@@"({{.*}}) #{{[0-9]+}} section "PAGE$x"
// CHECK-DAG: define internal i32 @"?filt$0@0@fwd_called_alloc_text@@"({{.*}}) #{{[0-9]+}} section "PAGE$x"
// CHECK-DAG: define dso_local i32 @fwd_called_code_seg({{.*}}) #{{[0-9]+}} section "PAGE"
// CHECK-DAG: define internal void @"?fin$0@0@fwd_called_code_seg@@"({{.*}}) #{{[0-9]+}} section "PAGE$x"
// CHECK-DAG: attributes #[[INITD_ATTR]] = {{{.*}}"coff-section-flags"="33554432"{{.*}}}
// CHECK-DAG: attributes #[[INITD_HELP_ATTR]] = {{{.*}}"coff-section-flags"="33554432"{{.*}}}
