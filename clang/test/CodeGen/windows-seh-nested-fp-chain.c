// RUN: %clang_cc1 %s -triple x86_64-pc-win32 -fms-extensions -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple i686-pc-win32 -fms-extensions -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple aarch64-windows -fms-extensions -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple thumbv7-windows -fms-extensions -emit-llvm -o - | FileCheck %s

// Verify that nested __finally helpers and __except filters inside __finally
// recover locals declared in each enclosing scope using that scope's own frame
// pointer (via immediate parent FP + spilled frame_pointer chain).

void use(int);

void test_3level_finally(void) {
  int host_var = 1001;
  __try {
    use(host_var);
  } __finally {
    int mid1_var = 2002;
    __try {
      use(mid1_var);
    } __finally {
      int mid2_var = 3003;
      __try {
        use(mid2_var);
      } __finally {
        use(host_var + mid1_var + mid2_var);
      }
    }
  }
}

// CHECK-LABEL: define internal {{.*}}void @"?fin$2@0@test_3level_finally@@"({{i8 noundef( zeroext)?}} %abnormal_termination, ptr noundef %frame_pointer)
// CHECK:       %[[MID1_FP_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?fin$1@0@test_3level_finally@@", ptr %frame_pointer, i32 0)
// CHECK:       %[[MID1_FP:.*]] = load ptr, ptr %[[MID1_FP_SLOT]]
// CHECK:       %[[HOST_FP_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?fin$0@0@test_3level_finally@@", ptr %[[MID1_FP]], i32 0)
// CHECK:       %[[HOST_FP:.*]] = load ptr, ptr %[[HOST_FP_SLOT]]
// CHECK:       %host_var = call ptr @llvm.localrecover(ptr @test_3level_finally, ptr %[[HOST_FP]], i32 0)
// CHECK:       %mid1_var = call ptr @llvm.localrecover(ptr @"?fin$0@0@test_3level_finally@@", ptr %[[MID1_FP]], i32 1)
// CHECK:       %mid2_var = call ptr @llvm.localrecover(ptr @"?fin$1@0@test_3level_finally@@", ptr %frame_pointer, i32 1)

void test_filter_in_finally(void) {
  int host_var = 11;
  __try {
    use(host_var);
  } __finally {
    int mid_var = 22;
    __try {
      use(mid_var);
    } __except (host_var + mid_var) {
      use(host_var);
    }
  }
}

// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@test_filter_in_finally@@"(
// CHECK:       %[[FIN0_FP:.*]] = call ptr @llvm.eh.recoverfp(ptr @"?fin$0@0@test_filter_in_finally@@", ptr %{{.*}})
// CHECK:       %[[F_HOST_FP_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?fin$0@0@test_filter_in_finally@@", ptr %[[FIN0_FP]], i32 0)
// CHECK:       %[[F_HOST_FP:.*]] = load ptr, ptr %[[F_HOST_FP_SLOT]]
// CHECK:       %host_var = call ptr @llvm.localrecover(ptr @test_filter_in_finally, ptr %[[F_HOST_FP]], i32 0)
// CHECK:       %mid_var = call ptr @llvm.localrecover(ptr @"?fin$0@0@test_filter_in_finally@@", ptr %[[FIN0_FP]], i32 1)

void test_finally_in_filter(void) {
  int host_var = 42;
  __try {
    use(host_var);
  } __except (({
    int filt_var = 7;
    __try {
      use(filt_var);
    } __finally {
      host_var += filt_var;
    }
    1;
  })) {
    use(host_var);
  }
}

// When an __except filter itself contains a nested __finally (or nested
// __except filter), it must lazily spill its llvm.eh.recoverfp result into a
// dedicated seh.parent.fp alloca and escape that slot (not arg[1], which does
// not exist on x86-32 0-arg filters and is the raw EstablisherFrame rather than
// the recovered frame pointer on realigned/large frames).
// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@test_finally_in_filter@@"(
// CHECK:       %[[HOST_FP:.*]] = call ptr @llvm.eh.recoverfp(ptr @test_finally_in_filter, ptr %{{.*}})
// CHECK:       %[[FP_SLOT:seh\.parent\.fp]] = alloca ptr
// CHECK:       store ptr %[[HOST_FP]], ptr %[[FP_SLOT]]
// CHECK:       call void (...) @llvm.localescape(ptr %[[FP_SLOT]], ptr %filt_var)
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@test_finally_in_filter@@"(
// CHECK:       %[[REC_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?filt$0@0@test_finally_in_filter@@", ptr %frame_pointer, i32 0)
// CHECK:       %[[REC_HOST:.*]] = load ptr, ptr %[[REC_SLOT]]
// CHECK:       %host_var = call ptr @llvm.localrecover(ptr @test_finally_in_filter, ptr %[[REC_HOST]], i32 0)
// CHECK:       %filt_var = call ptr @llvm.localrecover(ptr @"?filt$0@0@test_finally_in_filter@@", ptr %frame_pointer, i32 1)

void test_filter_in_filter(void) {
  int host_var = 99;
  __try {
    use(host_var);
  } __except (({
    int outer_f = 5;
    __try {
      use(outer_f);
    } __except (host_var + outer_f) {
      use(host_var);
    }
    1;
  })) {
    use(host_var);
  }
}

// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@test_filter_in_filter@@"(
// CHECK:       %[[FF_HOST:.*]] = call ptr @llvm.eh.recoverfp(ptr @test_filter_in_filter, ptr %{{.*}})
// CHECK:       %[[FF_SLOT:seh\.parent\.fp]] = alloca ptr
// CHECK:       store ptr %[[FF_HOST]], ptr %[[FF_SLOT]]
// CHECK:       call void (...) @llvm.localescape(ptr %[[FF_SLOT]], ptr %outer_f{{.*}})
// CHECK-LABEL: define internal {{.*}}i32 @"?filt$1@0@test_filter_in_filter@@"(
// CHECK:       %[[INNER_FP:.*]] = call ptr @llvm.eh.recoverfp(ptr @"?filt$0@0@test_filter_in_filter@@", ptr %{{.*}})
// CHECK:       %[[INNER_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?filt$0@0@test_filter_in_filter@@", ptr %[[INNER_FP]], i32 0)
// CHECK:       %[[INNER_HOST:.*]] = load ptr, ptr %[[INNER_SLOT]]
// CHECK:       %host_var = call ptr @llvm.localrecover(ptr @test_filter_in_filter, ptr %[[INNER_HOST]], i32 0)
// CHECK:       %outer_f = call ptr @llvm.localrecover(ptr @"?filt$0@0@test_filter_in_filter@@", ptr %[[INNER_FP]], i32 1)
