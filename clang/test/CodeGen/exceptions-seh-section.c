// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple i386-pc-windows-msvc -fms-extensions -fms-compatibility -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 -x c++ %s -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -emit-llvm -o - | FileCheck %s --check-prefix=CXX

#ifdef __cplusplus
extern "C" {
#endif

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

// Nested __try/__finally inside __finally (grandchild SEH helper).
__declspec(code_seg("PAGE")) int nested_fin_seh(int *p) {
  int r = 0;
  __try {
    r = *p;
  } __finally {
    __try {
      side(r);
    } __finally {
      side(r + 1);
    }
  }
  return r;
}

#ifdef __cplusplus
}

// Class-level __declspec(code_seg("SEC_A")) overridden by method definition
// __declspec(code_seg("SEC_B")) after an earlier call to the declaration:
// the outlined SEH helper must inherit SEC_B$x, not stale SEC_A$x.
struct __declspec(code_seg("SEC_A")) SegOverride {
  int f(int *p);
};
int call_seg_override(SegOverride *s, int *p) { return s->f(p); }
__declspec(code_seg("SEC_B")) int SegOverride::f(int *p) {
  int r = 0;
  __try {
    r = *p;
  } __finally {
    side(r);
  }
  return r;
}
#endif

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
// CHECK-DAG: define dso_local i32 @nested_fin_seh({{.*}}) #{{[0-9]+}} section "PAGE"
// CHECK-DAG: define internal void @"?fin$0@0@nested_fin_seh@@"({{.*}}) #{{[0-9]+}} section "PAGE$x"
// CHECK-DAG: define internal void @"?fin$1@0@nested_fin_seh@@"({{.*}}) #{{[0-9]+}} section "PAGE$x"
// IMAGE_SCN_MEM_DISCARDABLE | IMAGE_SCN_CNT_INITIALIZED_DATA = 0x02000040 = 33554496
// CHECK-DAG: attributes #[[INITD_ATTR]] = {{{.*}}"coff-section-flags"="33554496"{{.*}}}
// CHECK-DAG: attributes #[[INITD_HELP_ATTR]] = {{{.*}}"coff-section-flags"="33554496"{{.*}}}

// CXX-DAG: define dso_local noundef i32 @"?f@SegOverride@@QEAAHPEAH@Z"({{.*}}) #{{[0-9]+}} section "SEC_B"
// CXX-DAG: define internal void @"?fin$0@0@f@SegOverride@@"({{.*}}) #{{[0-9]+}} section "SEC_B$x"
