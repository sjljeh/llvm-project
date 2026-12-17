// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -emit-llvm -o - %s | FileCheck %s

struct Big {
  int a[8];
};

extern "C" void sink(int);

// When an indirect parameter (%s) is captured by an outlined SEH __finally
// helper, spillValueToSEHEntrySlot() must emit both the spill alloca at
// AllocaInsertPt and the initial store after AllocaInsertPt so all static
// entry-block allocas remain contiguous before the first non-alloca
// instruction.
//
// CHECK-LABEL: define dso_local void @test_indirect_param_spill(ptr {{.*}}%s)
// CHECK-LABEL: entry:
// CHECK-NEXT:    %s.indirect_addr = alloca ptr, align 8
// CHECK-NEXT:    %local_after = alloca i32, align 4
// CHECK-NEXT:    %s.spill = alloca ptr, align 8
// CHECK-NEXT:    call void (...) @llvm.localescape(ptr %s.spill)
// CHECK-NEXT:    store ptr %s, ptr %s.spill, align 8
// CHECK-NEXT:    store ptr %s, ptr %s.indirect_addr, align 8
// CHECK-NOT:     alloca
// CHECK-LABEL: define internal void @"?fin$0@0@test_indirect_param_spill@@"(
extern "C" void test_indirect_param_spill(Big s) {
  int local_after = 0;
  __try {
    local_after = 1;
    sink(local_after);
  } __finally {
    sink(s.a[0]);
  }
}
