// RUN: %clang_cc1 -emit-llvm -fms-extensions -fms-compatibility -triple x86_64-pc-windows-msvc %s -o - | FileCheck %s --check-prefix=IR
// RUN: %clang_cc1 -emit-obj -fms-extensions -fms-compatibility -triple x86_64-pc-windows-msvc %s -o %t.obj
// RUN: llvm-readobj --sections %t.obj | FileCheck %s --check-prefix=COFF

__declspec(code_seg("INIT")) void init_fn(void) {}
#pragma section("INIT", read, execute, discard)

#pragma data_seg("RODISC")
int rodisc_var = 42;
#pragma section("RODISC", read, discard)

// IR: @rodisc_var = dso_local constant i32 42, section "RODISC", align 4 #[[VAR_ATTR:[0-9]+]]
// IR: define dso_local void @init_fn() #[[FN_ATTR:[0-9]+]] section "INIT"
// IR-DAG: attributes #[[FN_ATTR]] = { {{.*}}"coff-section-flags"="33554432"{{.*}} }
// IR-DAG: attributes #[[VAR_ATTR]] = { "coff-section-flags"="33554432" }

// COFF: Name: INIT
// COFF: IMAGE_SCN_MEM_DISCARDABLE
// COFF: IMAGE_SCN_MEM_EXECUTE
// COFF: IMAGE_SCN_MEM_READ
// COFF: Name: RODISC
// COFF: IMAGE_SCN_MEM_DISCARDABLE
// COFF: IMAGE_SCN_MEM_READ
// COFF-NOT: IMAGE_SCN_MEM_WRITE
