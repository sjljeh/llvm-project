; RUN: opt -S -passes=globalopt %s | FileCheck %s
; RUN: opt -S -passes=globalopt %s | llc -mtriple=x86_64-pc-windows-msvc -o - | FileCheck %s --check-prefix=ASM

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

; 1. Internal alias COFF COMDAT leader to private global (pattern produced by
;    WholeProgramDevirt virtual constant propagation + LTO internalization):
;    GlobalOpt must transfer the name and internal linkage to the private global
;    instead of deleting the alias and orphaning the COMDAT.
$vt_leader = comdat any
@0 = private constant { [0 x i8], [1 x ptr], [4 x i8] } { [0 x i8] zeroinitializer, [1 x ptr] [ptr @live_fn], [4 x i8] c"\02\00\00\00" }, comdat($vt_leader)
@vt_leader = internal alias [1 x ptr], ptr @0

; 2. Internal alias COFF COMDAT leader to an external global that cannot be
;    renamed: uses may be resolved to the target, but the alias must be kept.
$ext_alias_leader = comdat any
@ext_target = dso_local global i32 7, comdat($ext_alias_leader)
@ext_alias_leader = internal alias i32, ptr @ext_target

; 3. Unused internal function that is a COFF COMDAT leader for a live
;    associative member: must not be deleted.
$fn_leader = comdat any

; 4. Unused internal alias that is a COFF COMDAT leader for a live global with
;    another associative member: must not be deleted.
$multi_alias_leader = comdat any
@multi_target = internal global i32 1, comdat($multi_alias_leader)
@multi_assoc = global i32 2, comdat($multi_alias_leader)
@multi_alias_leader = internal alias i32, ptr @multi_target

; 5. Write-only internal global that is a COFF COMDAT leader for another member:
;    processInternalGlobal must not erase the leader.
$wo_leader = comdat any
@wo_leader = internal global i32 0, comdat($wo_leader)
@wo_assoc = global i32 3, comdat($wo_leader)

; 6. Truly dead COFF COMDAT groups should still be deleted.
$dead_fn_leader = comdat any
$dead_alias_leader = comdat any
@dead_aliasee = internal global i32 0, comdat($dead_alias_leader)
@dead_alias_leader = internal alias i32, ptr @dead_aliasee

; 7. External alias targeting an internal COFF COMDAT leader: OptimizeGlobalAliases
;    must not rename the target and orphan its COMDAT.
$target_leader = comdat any
@target_leader = internal global i32 42, comdat($target_leader)
@target_assoc = global i32 99, comdat($target_leader)
@ext_to_leader = dso_local alias i32, ptr @target_leader

; 8. Unused internal alias COFF COMDAT leader whose aliasee is a naked function
;    skipped by OptimizeFunctions: deleteIfDead must not delete the alias and
;    leave the naked function in an orphaned COMDAT.
$naked_alias_leader = comdat any
@naked_alias_leader = internal alias void (), ptr @naked_aliasee

; CHECK-DAG: @vt_leader = internal constant { [0 x i8], [1 x ptr], [4 x i8] } {{.*}}, comdat
; CHECK-NOT: @vt_leader = internal alias
; CHECK-DAG: @ext_target = dso_local global i32 7, comdat($ext_alias_leader)
; CHECK-DAG: @ext_alias_leader = internal alias i32, ptr @ext_target
; CHECK-DAG: @multi_alias_leader = internal unnamed_addr global i32 1, comdat
; CHECK-DAG: @multi_assoc = local_unnamed_addr global i32 2, comdat($multi_alias_leader)
; CHECK-DAG: @wo_leader = internal unnamed_addr global i32 0, comdat
; CHECK-DAG: @wo_assoc = local_unnamed_addr global i32 3, comdat($wo_leader)
; CHECK-DAG: @target_leader = internal {{.*}}global i32 42, comdat
; CHECK-DAG: @target_assoc = {{.*}}global i32 99, comdat($target_leader)
; CHECK-DAG: @ext_to_leader = dso_local alias i32, ptr @target_leader
; CHECK-NOT: @naked_alias_leader = internal alias
; CHECK-NOT: @dead_fn_leader
; CHECK-NOT: @dead_fn_assoc
; CHECK-NOT: @dead_alias_leader
; CHECK-NOT: @dead_aliasee

; CHECK-LABEL: define internal fastcc void @fn_leader() unnamed_addr comdat
define internal void @fn_leader() comdat {
  ret void
}

; CHECK-LABEL: define internal fastcc void @fn_assoc() unnamed_addr #0 comdat($fn_leader)
define internal void @fn_assoc() #0 comdat($fn_leader) {
  ret void
}

define internal void @dead_fn_leader() comdat {
  ret void
}

define internal void @dead_fn_assoc() comdat($dead_fn_leader) {
  ret void
}

define void @live_fn() {
  call void @fn_assoc()
  store i32 99, ptr @wo_leader
  ret void
}

define ptr @use_vt() {
  ret ptr @vt_leader
}

define ptr @use_ext_alias() {
  ; CHECK-LABEL: define ptr @use_ext_alias()
  ; CHECK: ret ptr @ext_target
  ret ptr @ext_alias_leader
}

define i32 @use_multi() {
  %v = load i32, ptr @multi_target
  ret i32 %v
}

; CHECK-LABEL: define internal void @naked_alias_leader() #1 comdat
define internal void @naked_aliasee() #1 comdat($naked_alias_leader) {
  unreachable
}

attributes #0 = { noinline }
attributes #1 = { naked }

; ASM-DAG: .section .rdata,"dr",discard,vt_leader
; ASM-DAG: .section .data,"dw",discard,ext_alias_leader
; ASM-DAG: .section .data,"dw",discard,target_leader
; ASM-DAG: .section .data,"dw",associative,target_leader
; ASM-DAG: .section .text,"xr",discard,fn_leader
; ASM-DAG: .section .text,"xr",associative,fn_leader
; ASM-DAG: .section .text,"xr",discard,naked_alias_leader
