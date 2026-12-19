// REQUIRES: powerpc-registered-target
//
// RUN: %clangxx -target powerpcle-pc-windows-msvc12.0 -fms-extensions -fexceptions -fcxx-exceptions \
// RUN:   -Wno-jump-seh-finally -O2 -S -emit-llvm -o - %s | FileCheck %s --check-prefix=IR
// RUN: %clangxx -target powerpcle-pc-windows-msvc12.0 -fms-extensions -fexceptions -fcxx-exceptions \
// RUN:   -Wno-jump-seh-finally -O2 -S -mllvm -verify-machineinstrs -o %t.s %s
// RUN: FileCheck %s --check-prefix=ASM < %t.s
// RUN: %clangxx -target powerpcle-pc-windows-msvc12.0 -c -o %t.roundtrip.obj %t.s
// RUN: llvm-readobj --relocations %t.roundtrip.obj | FileCheck %s --check-prefix=OBJ
// RUN: %clangxx -target powerpcle-pc-windows-msvc12.0 -fms-extensions -fexceptions -fcxx-exceptions \
// RUN:   -Wno-jump-seh-finally -fasync-exceptions -fstack-protector-strong -O2 -c \
// RUN:   -mllvm -verify-machineinstrs -o %t.ssp.obj %s
// RUN: llvm-nm --undefined-only %t.ssp.obj | FileCheck %s --check-prefix=NM \
// RUN:   --implicit-check-not=__stack_chk_ --implicit-check-not=_local_unwind

extern "C" {
void may_fault(void);
int _setjmpex(void *jb);
void use_buf(const void *p);
int filter_helper(int v);
}

// 1. Capture-less outer SEH filter wrapping a nested __try/__except whose inner
//    filter captures a local from the root function. The outer filter must save
//    its incoming r2 establisher frame before reloading .toc so the nested
//    SEHFrameChain can recover the root frame via getOrCreateSEHParentFPSlot().
// IR-LABEL: define internal noundef {{.*}}i32 @"?filt$0@0@nested_filter_capture@@"(
// IR:         %[[R2VAL:.*]] = {{.*}}call i32 @llvm.read_register.i32(metadata !{{[0-9]+}})
// IR:         %[[EFP:.*]] = inttoptr i32 %[[R2VAL]] to ptr
// IR:         call void @llvm.write_register.i32(metadata !{{[0-9]+}}, i32 ptrtoint (ptr @.toc to i32))
// IR:         call ptr @llvm.eh.recoverfp(ptr {{.*}}@"?nested_filter_capture@@YAHH@Z", ptr %[[EFP]])
int nested_filter_capture(int x) {
  int local = x + 5;
  __try {
    may_fault();
  } __except (({
    int r = 0;
    __try {
      may_fault();
    } __except (filter_helper(local)) {
      r = 1;
    }
    r;
  })) {
    return local;
  }
  return 0;
}

// 2. _setjmpex inside a catch funclet receives the funclet's own establisher
//    frame (r1 + FuncletSize), not the parent's r31.
// ASM-LABEL: "?catch${{[0-9]+}}@?0??setjmpex_in_catch@@YAHPAX@Z@4HA":
// ASM:         stwu 1, -[[CATCH_FS:[0-9]+]](1)
// ASM:         .seh_endprologue
// ASM:         addi 4, 1, [[CATCH_FS]]
// ASM:         bl .._setjmpex
// ASM:         .seh_handlerdata "$cppxdata$?setjmpex_in_catch@@YAHPAX@Z"
int setjmpex_in_catch(void *jb) {
  try {
    may_fault();
  } catch (int) {
    return _setjmpex(jb);
  }
  return 0;
}

// 3. Overaligned catch-by-value (> 8-byte PPC32 stack alignment) catches by
//    reference (Adjectives = 11) and copies into a 32-byte aligned local.
struct alignas(32) Overaligned {
  int data[8];
  Overaligned(const Overaligned &o) {
    for (int i = 0; i < 8; ++i)
      data[i] = o.data[i];
  }
  ~Overaligned() {}
};

// IR-LABEL: define dso_local void @"?catch_overaligned@@YAXXZ"()
// IR:         catchpad within %{{.*}} [ptr @"??_R0?AUOveraligned@@@8", i32 11, ptr %{{.*}}]
//
// ASM-LABEL: "?catch_overaligned@@YAXXZ":
// ASM:         .long 11 # Adjectives
void catch_overaligned() {
  try {
    may_fault();
  } catch (Overaligned o) {
    use_buf(&o);
  }
}

// 4. SSP on Windows PPC uses __security_cookie (not GNU __stack_chk_guard),
//    and __finally bailout uses ..__jump_unwind (not .._local_unwind).
int ssp_and_bailout(volatile int *p) {
  char buf[32];
  use_buf(buf);
  __try {
    may_fault();
  } __finally {
    if (*p)
      return 9;
  }
  return 0;
}

// Verify -S -> -c round-trip preserved catch funclet HandlerData in .pdata.
// OBJ: Section {{.*}} .pdata {
// OBJ: IMAGE_REL_PPC_ADDR32 __CxxFrameHandler
// OBJ-NEXT: IMAGE_REL_PPC_ADDR32 .xdata
// OBJ: IMAGE_REL_PPC_ADDR32 __CxxFrameHandler
// OBJ-NEXT: IMAGE_REL_PPC_ADDR32 $cppxdata$?setjmpex_in_catch@@YAHPAX@Z
// OBJ: IMAGE_REL_PPC_ADDR32 __CxxFrameHandler
// OBJ-NEXT: IMAGE_REL_PPC_ADDR32 .xdata
// OBJ: IMAGE_REL_PPC_ADDR32 __CxxFrameHandler
// OBJ-NEXT: IMAGE_REL_PPC_ADDR32 $cppxdata$?catch_overaligned@@YAXXZ

// NM-DAG: U ..__jump_unwind
// NM-DAG: U __security_cookie
