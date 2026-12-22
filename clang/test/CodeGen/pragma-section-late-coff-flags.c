// REQUIRES: x86-registered-target
// RUN: %clang_cc1 -emit-llvm -fms-extensions -fms-compatibility -triple x86_64-pc-windows-msvc %s -o - | FileCheck %s --check-prefix=IR
// RUN: %clang_cc1 -emit-obj -fms-extensions -fms-compatibility -triple x86_64-pc-windows-msvc %s -o %t.obj
// RUN: llvm-readobj --sections %t.obj | FileCheck %s --check-prefix=COFF
// RUN: %clang_cc1 -x c++ -emit-llvm -fms-extensions -fms-compatibility -triple x86_64-pc-windows-msvc %s -o - | FileCheck %s --check-prefix=IR-CXX
// RUN: %clang_cc1 -x c++ -emit-obj -fms-extensions -fms-compatibility -triple x86_64-pc-windows-msvc %s -o %t.cxx.obj
// RUN: llvm-readobj --sections %t.cxx.obj | FileCheck %s --check-prefix=COFF-CXX

#ifdef __cplusplus
extern "C" {
#endif

__declspec(code_seg("INIT")) void init_fn(void) {}
__declspec(allocate("INIT")) const int init_data = 42;
#pragma section("INIT", read, execute, discard)

#pragma data_seg("RODISC")
int rodisc_var = 42;
#pragma section("RODISC", read, discard)

// Late explicit #pragma section("MYBSS", read, write) must clear stale
// IMAGE_SCN_CNT_UNINITIALIZED_DATA (128) attached when #pragma bss_seg was active.
#pragma bss_seg("MYBSS")
int mybss_var;
#pragma bss_seg()
#pragma section("MYBSS", read, write)

#ifdef __cplusplus
}
#endif

// IR-DAG: @init_data = dso_local constant i32 42, section "INIT", align 4 #[[INIT_DATA_ATTR:[0-9]+]]
// IR-DAG: @rodisc_var = dso_local constant i32 42, section "RODISC", align 4 #[[VAR_ATTR:[0-9]+]]
// IR-DAG: @mybss_var = dso_local global i32 0, section "MYBSS", align 4{{$}}
// IR-DAG: define dso_local void @init_fn() #[[FN_ATTR:[0-9]+]] section "INIT"
// IMAGE_SCN_MEM_DISCARDABLE | IMAGE_SCN_CNT_INITIALIZED_DATA = 0x02000040 = 33554496
// IR-DAG: attributes #[[FN_ATTR]] = { {{.*}}"coff-section-flags"="33554496"{{.*}} }
// IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_DISCARDABLE = 0x22000000 = 570425344
// IR-DAG: attributes #[[INIT_DATA_ATTR]] = { "coff-section-flags"="570425344" }
// IR-DAG: attributes #[[VAR_ATTR]] = { "coff-section-flags"="33554432" }

// IR-CXX-DAG: @mybss_var = dso_local global i32 0, section "MYBSS", align 4{{$}}

// COFF: Name: INIT
// COFF: IMAGE_SCN_CNT_INITIALIZED_DATA
// COFF: IMAGE_SCN_MEM_DISCARDABLE
// COFF: IMAGE_SCN_MEM_EXECUTE
// COFF: IMAGE_SCN_MEM_READ
// COFF: Name: RODISC
// COFF: IMAGE_SCN_MEM_DISCARDABLE
// COFF: IMAGE_SCN_MEM_READ
// COFF-NOT: IMAGE_SCN_MEM_WRITE
// COFF: Name: MYBSS
// COFF: IMAGE_SCN_CNT_INITIALIZED_DATA
// COFF: IMAGE_SCN_MEM_READ
// COFF: IMAGE_SCN_MEM_WRITE

// COFF-CXX: Name: MYBSS
// COFF-CXX: IMAGE_SCN_CNT_INITIALIZED_DATA
// COFF-CXX: IMAGE_SCN_MEM_READ
// COFF-CXX: IMAGE_SCN_MEM_WRITE
