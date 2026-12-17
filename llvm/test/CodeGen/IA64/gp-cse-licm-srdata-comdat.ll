; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -code-model=large -verify-machineinstrs < %s | FileCheck %s --check-prefix=LARGE
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -filetype=obj < %s | llvm-readobj -S -r - | FileCheck %s --check-prefix=COFFOBJ

@big_table = external global [64 x i64], align 8
@helper_fn = external global ptr, align 8

$str_small = comdat any
@str_small = linkonce_odr dso_local unnamed_addr constant [5 x i8] c"test\00", comdat, align 1

$str_empty = comdat any
@str_empty = linkonce_odr dso_local unnamed_addr constant [1 x i8] zeroinitializer, comdat, align 1

$str_large = comdat any
@str_large = linkonce_odr dso_local unnamed_addr constant [9 x i8] c"12345678\00", comdat, align 1

$rw_small_comdat = comdat any
@rw_small_comdat = linkonce_odr dso_local global i64 7, comdat, align 8

$reloc_small_comdat = comdat any
@reloc_small_comdat = linkonce_odr dso_local constant ptr @big_table, comdat, align 8

$overalign_comdat = comdat any
@overalign_comdat = linkonce_odr dso_local constant i32 42, comdat, align 64

$nodedup_comdat = comdat nodeduplicate
@nodedup_comdat = linkonce_odr dso_local constant i32 99, comdat, align 4

$custom_rodata_comdat = comdat any
@custom_rodata_comdat = linkonce_odr dso_local constant [4 x i8] c"abc\00", comdat, align 1 #0
attributes #0 = { "rodata-section"=".myro" }

declare void @ext_callee(ptr)
declare void @may_throw()
declare i32 @__gxx_personality_v0(...)
declare void @llvm.ia64.setreg(i32, i64)

; 1. Cross-block & cross-indirect-call MachineCSE on PSEUDO_LOAD_GLOBAL_ADDR:
;    Materialize @big_table once despite an intervening indirect call, while
;    preserving GP save/restore in the frame.
define i64 @cse_global_across_indirect_call(ptr %fn, i64 %cond) {
; WIN-LABEL: .proc .cse_global_across_indirect_call
; WIN-DAG:   mov [[GP:r[0-9]+]] = r1
; WIN-DAG:   @ltoff(big_table)
; WIN-NOT:   @ltoff(big_table)
; WIN:       br.call.sptk.many b0 = b6
; WIN:       mov r1 = [[GP]]
; WIN-NOT:   @ltoff(big_table)
; WIN:       .endp .cse_global_across_indirect_call
;
; ELF-LABEL: .proc cse_global_across_indirect_call
; ELF-DAG:   mov [[GP:r[0-9]+]] = r1
; ELF-DAG:   @ltoffx(big_table)
; ELF-NOT:   @ltoffx(big_table)
; ELF:       br.call.sptk.many b0 = b6
; ELF:       mov r1 = [[GP]]
; ELF-NOT:   @ltoffx(big_table)
; ELF:       .endp cse_global_across_indirect_call
entry:
  %v0 = load i64, ptr @big_table, align 8
  %cmp = icmp ne i64 %cond, 0
  br i1 %cmp, label %then, label %else

then:
  call void %fn(i64 %v0)
  %p1 = getelementptr inbounds [64 x i64], ptr @big_table, i64 0, i64 1
  %v1 = load i64, ptr %p1, align 8
  br label %join

else:
  %p2 = getelementptr inbounds [64 x i64], ptr @big_table, i64 0, i64 2
  %v2 = load i64, ptr %p2, align 8
  br label %join

join:
  %phi = phi i64 [ %v1, %then ], [ %v2, %else ]
  %p3 = getelementptr inbounds [64 x i64], ptr @big_table, i64 0, i64 3
  %v3 = load i64, ptr %p3, align 8
  %sum = add i64 %phi, %v3
  ret i64 %sum
}

; 2. EarlyMachineLICM hoists both PSEUDO_LOAD_GLOBAL_ADDR and PSEUDO_LOAD_FPTR
;    out of a loop containing an indirect call.
define i64 @licm_global_and_fptr_across_indirect_call(ptr %fn, i64 %n) {
; WIN-LABEL: .proc .licm_global_and_fptr_across_indirect_call
; WIN-DAG:   @ltoff(big_table)
; WIN-DAG:   @ltoff(ext_callee)
; WIN-NOT:   @ltoff(big_table)
; WIN-NOT:   @ltoff(ext_callee)
; WIN:       br.call.sptk.many b0 = b6
; WIN-NOT:   @ltoff(big_table)
; WIN-NOT:   @ltoff(ext_callee)
; WIN:       .endp .licm_global_and_fptr_across_indirect_call
;
; ELF-LABEL: .proc licm_global_and_fptr_across_indirect_call
; ELF-DAG:   @ltoffx(big_table)
; ELF-DAG:   @ltoff(@fptr(ext_callee))
; ELF-NOT:   @ltoffx(big_table)
; ELF-NOT:   @ltoff(@fptr(ext_callee))
; ELF:       br.call.sptk.many b0 = b6
; ELF-NOT:   @ltoffx(big_table)
; ELF-NOT:   @ltoff(@fptr(ext_callee))
; ELF:       .endp licm_global_and_fptr_across_indirect_call
entry:
  %guard = icmp sgt i64 %n, 0
  br i1 %guard, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc2, %loop ]
  call void %fn(ptr @ext_callee)
  %p = getelementptr inbounds [64 x i64], ptr @big_table, i64 0, i64 %i
  %v = load i64, ptr %p, align 8
  %acc2 = add i64 %acc, %v
  %next = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop

exit:
  %res = phi i64 [ 0, %entry ], [ %acc2, %loop ]
  ret i64 %res
}

; 2b. Partial-redundancy triangle MachinePRE + MachineCSE hoists @big_table to
;     the common dominator despite an indirect call on the path.
define i64 @pre_global_triangle_with_indirect_call(ptr %fn, i64 %cond) {
; WIN-LABEL: .proc .pre_global_triangle_with_indirect_call
; WIN:       @ltoff(big_table)
; WIN-NOT:   @ltoff(big_table)
; WIN:       .endp .pre_global_triangle_with_indirect_call
;
; ELF-LABEL: .proc pre_global_triangle_with_indirect_call
; ELF:       @ltoffx(big_table)
; ELF-NOT:   @ltoffx(big_table)
; ELF:       .endp pre_global_triangle_with_indirect_call
entry:
  %cmp = icmp ne i64 %cond, 0
  br i1 %cmp, label %then, label %join

then:
  call void %fn(i64 1)
  %p1 = getelementptr inbounds [64 x i64], ptr @big_table, i64 0, i64 1
  %v1 = load i64, ptr %p1, align 8
  br label %join

join:
  %acc = phi i64 [ %v1, %then ], [ 0, %entry ]
  %p2 = getelementptr inbounds [64 x i64], ptr @big_table, i64 0, i64 2
  %v2 = load i64, ptr %p2, align 8
  %res = add i64 %acc, %v2
  ret i64 %res
}

; 3. NEGATIVE (Inline-Asm r1 Clobber Safety): MachineCSE MUST NOT reuse a
;    GP-based global address load across an inline asm that clobbers r1.
define i64 @no_cse_across_inlineasm_r1_clobber(i64 %cond) {
; WIN-LABEL: .proc .no_cse_across_inlineasm_r1_clobber
; WIN:       @ltoff(big_table)
; WIN:       //APP
; WIN:       //NO_APP
; WIN:       @ltoff(big_table)
; WIN:       .endp .no_cse_across_inlineasm_r1_clobber
;
; ELF-LABEL: .proc no_cse_across_inlineasm_r1_clobber
; ELF:       @ltoffx(big_table)
; ELF:       //APP
; ELF:       //NO_APP
; ELF:       @ltoffx(big_table)
; ELF:       .endp no_cse_across_inlineasm_r1_clobber
entry:
  %v0 = load volatile i64, ptr @big_table, align 8
  %cmp = icmp ne i64 %cond, 0
  br i1 %cmp, label %mid, label %exit

mid:
  call void asm sideeffect "nop.m 0", "~{r1}"()
  br label %after

after:
  %v1 = load volatile i64, ptr @big_table, align 8
  %sum = add i64 %v0, %v1
  ret i64 %sum

exit:
  ret i64 %v0
}

; 3b. NEGATIVE (__setReg GP Write Safety): MachineCSE MUST NOT reuse a
;     GP-based global address load across llvm.ia64.setreg modifying r1 (1025).
define i64 @no_cse_across_setreg_gp(i64 %new_gp, i64 %cond) {
; WIN-LABEL: .proc .no_cse_across_setreg_gp
; WIN:       @ltoff(big_table)
; WIN:       mov r1 =
; WIN:       @ltoff(big_table)
; WIN:       .endp .no_cse_across_setreg_gp
;
; ELF-LABEL: .proc no_cse_across_setreg_gp
; ELF:       @ltoffx(big_table)
; ELF:       mov r1 =
; ELF:       @ltoffx(big_table)
; ELF:       .endp no_cse_across_setreg_gp
entry:
  %v0 = load volatile i64, ptr @big_table, align 8
  %cmp = icmp ne i64 %cond, 0
  br i1 %cmp, label %mid, label %exit

mid:
  call void @llvm.ia64.setreg(i32 1025, i64 %new_gp)
  br label %after

after:
  %v1 = load volatile i64, ptr @big_table, align 8
  %sum = add i64 %v0, %v1
  ret i64 %sum

exit:
  ret i64 %v0
}

; 4. ELF C++ EH landing pad safety: compiles cleanly with verifier and does not
;    treat r1 as caller-preserved on ELF personality functions.
define i64 @elf_eh_global_addr() personality ptr @__gxx_personality_v0 {
; CHECK-LABEL: .proc {{.?}}elf_eh_global_addr
; ELF:         @ltoffx(big_table)
; CHECK:       .endp {{.?}}elf_eh_global_addr
entry:
  %v0 = load volatile i64, ptr @big_table, align 8
  invoke void @may_throw()
          to label %normal unwind label %lpad

normal:
  ret i64 %v0

lpad:
  %lp = landingpad { ptr, i32 }
          catch ptr null
  %v1 = load volatile i64, ptr @big_table, align 8
  %sum = add i64 %v0, %v1
  ret i64 %sum
}

; 5. Small WinCOFF COMDAT read-only constants (<= 8 bytes) use 1-op @gprel
;    in .srdata; large, writable, relocating, over-aligned, non-any COMDATs,
;    and large-code-model accesses stay on @ltoff.
define ptr @addr_str_small() {
; WIN-LABEL:   .proc .addr_str_small
; WIN:         addl r8 = @gprel(str_small), r1
; WIN-NOT:     @ltoff(str_small)
; WIN:         .endp .addr_str_small
; LARGE-LABEL: .proc .addr_str_small
; LARGE:       @ltoff(str_small)
; LARGE:       .endp .addr_str_small
  ret ptr @str_small
}

define ptr @addr_str_empty() {
; WIN-LABEL: .proc .addr_str_empty
; WIN:       addl r8 = @gprel(str_empty), r1
; WIN-NOT:   @ltoff(str_empty)
; WIN:       .endp .addr_str_empty
  ret ptr @str_empty
}

define ptr @addr_str_large() {
; WIN-LABEL: .proc .addr_str_large
; WIN:       @ltoff(str_large)
; WIN-NOT:   @gprel(str_large)
; WIN:       .endp .addr_str_large
  ret ptr @str_large
}

define ptr @addr_rw_small_comdat() {
; WIN-LABEL: .proc .addr_rw_small_comdat
; WIN:       @ltoff(rw_small_comdat)
; WIN-NOT:   @gprel(rw_small_comdat)
; WIN:       .endp .addr_rw_small_comdat
  ret ptr @rw_small_comdat
}

define ptr @addr_reloc_small_comdat() {
; WIN-LABEL: .proc .addr_reloc_small_comdat
; WIN:       @ltoff(reloc_small_comdat)
; WIN-NOT:   @gprel(reloc_small_comdat)
; WIN:       .endp .addr_reloc_small_comdat
  ret ptr @reloc_small_comdat
}

define ptr @addr_overalign_comdat() {
; WIN-LABEL: .proc .addr_overalign_comdat
; WIN:       @ltoff(overalign_comdat)
; WIN-NOT:   @gprel(overalign_comdat)
; WIN:       .endp .addr_overalign_comdat
  ret ptr @overalign_comdat
}

define ptr @addr_nodedup_comdat() {
; WIN-LABEL: .proc .addr_nodedup_comdat
; WIN:       @ltoff(nodedup_comdat)
; WIN-NOT:   @gprel(nodedup_comdat)
; WIN:       .endp .addr_nodedup_comdat
  ret ptr @nodedup_comdat
}

define ptr @addr_custom_rodata_comdat() {
; WIN-LABEL: .proc .addr_custom_rodata_comdat
; WIN:       @ltoff(custom_rodata_comdat)
; WIN-NOT:   @gprel(custom_rodata_comdat)
; WIN:       .endp .addr_custom_rodata_comdat
  ret ptr @custom_rodata_comdat
}

; Verify emitted WinCOFF .section directives for .srdata COMDATs vs .rdata.
; WIN: .section .srdata,"dr",discard,str_small
; WIN: .section .srdata,"dr",discard,str_empty
; WIN: .section .rdata,"dr",discard,str_large
; WIN: .section .data,"dw",discard,rw_small_comdat
; WIN: .section .rdata,"dr",discard,reloc_small_comdat
; WIN: .section .rdata,"dr",discard,overalign_comdat
; WIN: .section .rdata,"dr",one_only,nodedup_comdat
; WIN: .section .myro,"dr",discard,custom_rodata_comdat

; Verify COFF object emits IMAGE_SCN_GPREL + IMAGE_SCN_LNK_COMDAT on .srdata
; and IMAGE_REL_IA64_GPREL22 for str_small / str_empty.
; COFFOBJ: Name: .srdata
; COFFOBJ: IMAGE_SCN_CNT_INITIALIZED_DATA
; COFFOBJ: IMAGE_SCN_GPREL
; COFFOBJ: IMAGE_SCN_LNK_COMDAT
; COFFOBJ: IMAGE_SCN_MEM_READ
; COFFOBJ: IMAGE_REL_IA64_GPREL22 str_small
; COFFOBJ: IMAGE_REL_IA64_GPREL22 str_empty
