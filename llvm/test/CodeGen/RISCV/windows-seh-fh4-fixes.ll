; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=riscv64-pc-windows-msvc -filetype=obj < %s -o %t.obj
; RUN: llvm-readobj --unwind %t.obj | FileCheck %s --check-prefix=OBJ
; RUN: llc -mtriple=riscv64-pc-windows-msvc -mattr=+rva23u64,+zicfiss -verify-machineinstrs < %s | FileCheck %s --check-prefix=ZICFISS
; RUN: llc -mtriple=riscv64-pc-windows-msvc -mattr=+rva23u64,+zicfiss -filetype=obj < %s -o %t.ss.obj

declare i32 @__CxxFrameHandler4(...)
declare i32 @__C_specific_handler(...)
declare void @may_throw()
declare void @dtor(ptr) nounwind
declare void @sink(ptr)
declare void @ext_clobber()
declare void @many_args(i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64)

@ti_int = external global ptr

; 1. Exact 2048-byte leaf frame: prologue `addi sp, sp, -2048` (4B, ALLOC_M w=0)
;    and epilogue `sub sp, sp, t1` (ALLOC_CHKSTK 2048) must assemble cleanly.
; CHECK-LABEL: leaf_exact_2048:
; CHECK:       addi sp, sp, -2048
; CHECK-NEXT:  .seh_stackalloc 2048
; CHECK:       .seh_startepilogue
; CHECK:       sub sp, sp, t1
; CHECK-NEXT:  .seh_stackalloc_chkstk 2048
; OBJ:         Function: .text (0x0)
; OBJ:         ALLOC_M 2048 (w=0)
; OBJ:         ALLOC_CHKSTK 2048
define void @leaf_exact_2048(ptr %p) uwtable {
entry:
  %buf = alloca [2032 x i8], align 16
  store volatile i8 42, ptr %buf
  %v = load volatile i8, ptr %buf
  store i8 %v, ptr %p
  ret void
}

; 2. C++ FH4 multi-catch objects must receive distinct negative CFA-relative
;    slots inside the callee frame (never sp_entry + 0 / 16(s0)), and
;    Zicfiss CATCHRET/CLEANUPRET must lower cleanly via c.sspopchk t0; jr t0.
; CHECK-LABEL: fh4_multi_catch:
; CHECK:       "?catch$3@?0?fh4_multi_catch@4HA":
; CHECK-NOT:   lw {{.*}}, 16(s0)
; CHECK:       lw {{.*}}, 28(s0)
; CHECK:       "?catch$5@?0?fh4_multi_catch@4HA":
; CHECK:       ld {{.*}}, 16(s0)
; CHECK:       $handlerMap$0$fh4_multi_catch:
; CHECK:       .ascii "\017\374\377\377\377"
; CHECK:       .ascii "\017\360\377\377\377"
; ZICFISS-LABEL: "?catch$3@?0?fh4_multi_catch@4HA":
; ZICFISS:       sspush ra
; ZICFISS:       ld t0, {{[0-9]+}}(sp)
; ZICFISS:       sspopchk t0
; ZICFISS:       jr t0
define i32 @fh4_multi_catch() uwtable personality ptr @__CxxFrameHandler4 {
entry:
  %e1 = alloca i32, align 4
  %e2 = alloca i64, align 8
  invoke void @may_throw()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.int, label %catch.i64] unwind to caller

catch.int:
  %cp1 = catchpad within %cs [ptr @ti_int, i32 0, ptr %e1]
  %v1 = load i32, ptr %e1, align 4
  catchret from %cp1 to label %ret1

catch.i64:
  %cp2 = catchpad within %cs [ptr @ti_int, i32 0, ptr %e2]
  %v2 = load i64, ptr %e2, align 8
  %t2 = trunc i64 %v2 to i32
  catchret from %cp2 to label %ret2

ret1:
  ret i32 %v1

ret2:
  ret i32 %t2

done:
  ret i32 0
}

; 3. Direct FH4 cleanup with dynamic alloca: ObjectOffset must be negative
;    CFA-relative (sp_entry-relative), invariant under dynamic alloca, and the
;    now-unused cleanup funclet must be erased.
; CHECK-LABEL: fh4_direct_dtor_alloca:
; CHECK-NOT:   "?dtor$
; CHECK:       $stateUnwindMap$fh4_direct_dtor_alloca:
; CHECK:       .word dtor@IMGREL
; CHECK-NEXT:  .ascii "\017{{.*}}"
define void @fh4_direct_dtor_alloca(i64 %n) uwtable personality ptr @__CxxFrameHandler4 {
entry:
  %obj = alloca i64, align 8
  %dyn = alloca i8, i64 %n, align 16
  call void @sink(ptr %dyn)
  call void @sink(ptr %obj)
  invoke void @may_throw()
          to label %done unwind label %ehcleanup

ehcleanup:
  %cp = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}

; 4. Over-aligned C++ FH4 function (align 64): must force BP (s1) and recover
;    parent BP from a1 in BOTH cleanup and catch funclets (never read off sp!).
; CHECK-LABEL: fh4_overaligned:
; CHECK:       andi sp, sp, -64
; CHECK:       mv s1, sp
; CHECK:       "?dtor$3@?0?fh4_overaligned@4HA":
; CHECK:       .seh_endprologue
; CHECK:       addi s1, a1, -{{[0-9]+}}
; CHECK:       andi s1, s1, -64
; CHECK:       addi a0, s1, {{[0-9]+}}
; CHECK:       call dtor
; CHECK:       "?catch$4@?0?fh4_overaligned@4HA":
; CHECK:       .seh_endprologue
; CHECK:       addi s1, a1, -{{[0-9]+}}
; CHECK:       andi s1, s1, -64
; CHECK:       lw {{.*}}, 28(s0)
; CHECK:       lb {{.*}}, {{[0-9]+}}(s1)
define i32 @fh4_overaligned(i8 %x) uwtable personality ptr @__CxxFrameHandler4 {
entry:
  %buf = alloca [128 x i8], align 64
  %obj = alloca i64, align 8
  %e = alloca i32, align 4
  store i8 %x, ptr %buf, align 64
  call void @sink(ptr %buf)
  call void @sink(ptr %obj)
  invoke void @may_throw()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind label %ehcleanup

catch:
  %cp = catchpad within %cs [ptr @ti_int, i32 0, ptr %e]
  %ev = load i32, ptr %e, align 4
  %p127 = getelementptr inbounds [128 x i8], ptr %buf, i64 0, i64 127
  %bv = load i8, ptr %p127, align 1
  %bext = sext i8 %bv to i32
  %sum = add i32 %ev, %bext
  catchret from %cp to label %ret.catch

ehcleanup:
  %clean = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %clean) ]
  cleanupret from %clean unwind to caller

ret.catch:
  ret i32 %sum

done:
  ret i32 0
}

; 5. /GS + overaligned stack + dynamic alloca must emit __GSHandlerCheck with
;    GS_HAS_ALIGN (bit 2), negative AlignedBaseOffset, and alignment 64.
; CHECK-LABEL: gs_overaligned_alloca:
; CHECK:       .seh_handler __GSHandlerCheck, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK:       .word {{[0-9]+}} # GS handler data
; CHECK-NEXT:  .word -{{[0-9]+}} # GS aligned base offset
; CHECK-NEXT:  .word 64 # GS stack alignment
define void @gs_overaligned_alloca(i64 %n) uwtable sspstrong {
entry:
  %buf = alloca [64 x i8], align 64
  %dyn = alloca i8, i64 %n, align 16
  call void @sink(ptr %buf)
  call void @sink(ptr %dyn)
  ret void
}

; 6. EH funclet with >2047 B outgoing call frame must use Split-SP so CSR
;    spills/restores stay within 12-bit immediates (2-byte c.sdsp/c.ldsp).
; CHECK-LABEL: "?dtor$2@?0?funclet_big_call@4HA":
; CHECK:       addi sp, sp, -{{[0-9]+}}
; CHECK:       .seh_stackalloc_c
; CHECK:       sd ra, {{[0-9]+}}(sp)
; CHECK:       .seh_save_reg_c ra,
; CHECK:       sub sp, sp, t1
; CHECK:       .seh_stackalloc_chkstk
define void @funclet_big_call() uwtable personality ptr @__CxxFrameHandler4 {
entry:
  invoke void @may_throw()
          to label %done unwind label %ehcleanup

ehcleanup:
  %cp = cleanuppad within none []
  call void @many_args(i64 0, i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8, i64 9, i64 10, i64 11, i64 12, i64 13, i64 14, i64 15, i64 16, i64 17, i64 18, i64 19, i64 20, i64 21, i64 22, i64 23, i64 24, i64 25, i64 26, i64 27, i64 28, i64 29, i64 30, i64 31, i64 32, i64 33, i64 34, i64 35, i64 36, i64 37, i64 38, i64 39, i64 40, i64 41, i64 42, i64 43, i64 44, i64 45, i64 46, i64 47, i64 48, i64 49, i64 50, i64 51, i64 52, i64 53, i64 54, i64 55, i64 56, i64 57, i64 58, i64 59, i64 60, i64 61, i64 62, i64 63, i64 64, i64 65, i64 66, i64 67, i64 68, i64 69, i64 70, i64 71, i64 72, i64 73, i64 74, i64 75, i64 76, i64 77, i64 78, i64 79, i64 80, i64 81, i64 82, i64 83, i64 84, i64 85, i64 86, i64 87, i64 88, i64 89, i64 90, i64 91, i64 92, i64 93, i64 94, i64 95, i64 96, i64 97, i64 98, i64 99, i64 100, i64 101, i64 102, i64 103, i64 104, i64 105, i64 106, i64 107, i64 108, i64 109, i64 110, i64 111, i64 112, i64 113, i64 114, i64 115, i64 116, i64 117, i64 118, i64 119, i64 120, i64 121, i64 122, i64 123, i64 124, i64 125, i64 126, i64 127, i64 128, i64 129, i64 130, i64 131, i64 132, i64 133, i64 134, i64 135, i64 136, i64 137, i64 138, i64 139, i64 140, i64 141, i64 142, i64 143, i64 144, i64 145, i64 146, i64 147, i64 148, i64 149, i64 150, i64 151, i64 152, i64 153, i64 154, i64 155, i64 156, i64 157, i64 158, i64 159, i64 160, i64 161, i64 162, i64 163, i64 164, i64 165, i64 166, i64 167, i64 168, i64 169, i64 170, i64 171, i64 172, i64 173, i64 174, i64 175, i64 176, i64 177, i64 178, i64 179, i64 180, i64 181, i64 182, i64 183, i64 184, i64 185, i64 186, i64 187, i64 188, i64 189, i64 190, i64 191, i64 192, i64 193, i64 194, i64 195, i64 196, i64 197, i64 198, i64 199, i64 200, i64 201, i64 202, i64 203, i64 204, i64 205, i64 206, i64 207, i64 208, i64 209, i64 210, i64 211, i64 212, i64 213, i64 214, i64 215, i64 216, i64 217, i64 218, i64 219, i64 220, i64 221, i64 222, i64 223, i64 224, i64 225, i64 226, i64 227, i64 228, i64 229, i64 230, i64 231, i64 232, i64 233, i64 234, i64 235, i64 236, i64 237, i64 238, i64 239, i64 240, i64 241, i64 242, i64 243, i64 244, i64 245, i64 246, i64 247, i64 248, i64 249, i64 250, i64 251, i64 252, i64 253, i64 254, i64 255, i64 256, i64 257, i64 258, i64 259, i64 260, i64 261, i64 262, i64 263, i64 264, i64 265) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}

; 7. RVV riscv_vector_cc CSR spills emit .seh_alloc_v + .seh_save_vreg and
;    assemble cleanly under +rva23u64.
; ZICFISS-LABEL: rvv_vec_csr:
; ZICFISS:       .seh_alloc_v 19
; ZICFISS:       .seh_save_vreg v1, 1, 18
; ZICFISS:       .seh_save_vreg v2, 2, 16
; ZICFISS:       .seh_save_vreg v4, 4, 12
; ZICFISS:       .seh_save_vreg v24, 8, 4
; ZICFISS:       .seh_startepilogue
; ZICFISS:       .seh_save_vreg v1, 1, 18
; ZICFISS:       .seh_save_vreg v2, 2, 16
; ZICFISS:       .seh_save_vreg v4, 4, 12
; ZICFISS:       .seh_save_vreg v24, 8, 4
; ZICFISS:       sub sp, sp, {{.*}}
; ZICFISS:       .seh_alloc_v 19
define dso_local riscv_vector_cc <vscale x 2 x i64> @rvv_vec_csr(<vscale x 2 x i64> %a, <vscale x 2 x i64> %b) uwtable "target-features"="+v" {
entry:
  call void @ext_clobber()
  %sum = add <vscale x 2 x i64> %a, %b
  ret <vscale x 2 x i64> %sum
}
