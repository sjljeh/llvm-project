; RUN: llc -mtriple=x86_64-pc-windows-msvc -verify-machineinstrs -o - %s | FileCheck %s --check-prefix=ASM-X64
; RUN: llc -mtriple=x86_64-pc-windows-msvc -verify-machineinstrs -filetype=obj -o - %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=OBJ-X64

%struct.Wrapper = type { i32, i32, i32 }

declare i32 @__CxxFrameHandler4(...)
declare void @leaf_ctor(ptr, i32)
declare void @leaf_dtor(ptr) nounwind
declare void @may_throw()

; 1. DtorWithObj with non-zero constant GEP offset (GEP in parent block):
;    cleanup funclet must be eliminated completely.
define void @subobject_gep_in_parent() personality ptr @__CxxFrameHandler4 {
; ASM-X64-LABEL: subobject_gep_in_parent:
; ASM-X64-NOT: ?dtor$
; ASM-X64: $stateUnwindMap$subobject_gep_in_parent:
; ASM-X64:   .long leaf_dtor@IMGREL
; OBJ-X64: StartAddress: subobject_gep_in_parent
; OBJ-X64: UnwindMapEntries [
; OBJ-X64:   Type: DtorWithObj
; OBJ-X64:   Action: leaf_dtor
; OBJ-X64:   ObjectOffset: 0x
entry:
  %w = alloca %struct.Wrapper, align 4
  %a = getelementptr inbounds %struct.Wrapper, ptr %w, i32 0, i32 1
  call void @leaf_ctor(ptr %a, i32 1)
  invoke void @may_throw()
          to label %done unwind label %cleanup

done:
  call void @leaf_dtor(ptr %a)
  ret void

cleanup:
  %cp = cleanuppad within none []
  call void @leaf_dtor(ptr %a) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; 2. DtorWithObj with non-zero constant GEP inside the cleanuppad block itself:
define void @subobject_gep_in_cleanup() personality ptr @__CxxFrameHandler4 {
; ASM-X64-LABEL: subobject_gep_in_cleanup:
; ASM-X64-NOT: ?dtor$
; ASM-X64: $stateUnwindMap$subobject_gep_in_cleanup:
; ASM-X64:   .long leaf_dtor@IMGREL
; OBJ-X64: StartAddress: subobject_gep_in_cleanup
; OBJ-X64:   Type: DtorWithObj
; OBJ-X64:   Action: leaf_dtor
entry:
  %w = alloca %struct.Wrapper, align 4
  %a = getelementptr inbounds %struct.Wrapper, ptr %w, i32 0, i32 2
  call void @leaf_ctor(ptr %a, i32 2)
  invoke void @may_throw()
          to label %done unwind label %cleanup

done:
  call void @leaf_dtor(ptr %a)
  ret void

cleanup:
  %cp = cleanuppad within none []
  %a_in_cleanup = getelementptr inbounds i8, ptr %w, i64 8
  call void @leaf_dtor(ptr %a_in_cleanup) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; 3. DtorWithPtrToObj on -O2 SSA constructor pointers (%this Argument and
;    parent-block GEP %this + 4): materializeFH4DirectPtrSpills must spill them
;    into static parent slots and eliminate BOTH cleanup funclets.
define ptr @ctor_ssa_ptr_members(ptr %this) personality ptr @__CxxFrameHandler4 {
; ASM-X64-LABEL: ctor_ssa_ptr_members:
; ASM-X64-NOT: ?dtor$
; ASM-X64: $stateUnwindMap$ctor_ssa_ptr_members:
; ASM-X64:   .long leaf_dtor@IMGREL
; ASM-X64:   .long leaf_dtor@IMGREL
; OBJ-X64: StartAddress: ctor_ssa_ptr_members
; OBJ-X64:   Type: DtorWithPtrToObj
; OBJ-X64:   Action: leaf_dtor
; OBJ-X64:   Type: DtorWithPtrToObj
; OBJ-X64:   Action: leaf_dtor
entry:
  call void @leaf_ctor(ptr %this, i32 1)
  %m1 = getelementptr inbounds i8, ptr %this, i64 4
  invoke void @leaf_ctor(ptr %m1, i32 2)
          to label %cont unwind label %cleanup0

cont:
  %m2 = getelementptr inbounds i8, ptr %this, i64 8
  invoke void @leaf_ctor(ptr %m2, i32 3)
          to label %done unwind label %cleanup1

done:
  ret ptr %this

cleanup1:
  %cp1 = cleanuppad within none []
  call void @leaf_dtor(ptr %m1) [ "funclet"(token %cp1) ]
  cleanupret from %cp1 unwind label %cleanup0

cleanup0:
  %cp0 = cleanuppad within none []
  call void @leaf_dtor(ptr %this) [ "funclet"(token %cp0) ]
  cleanupret from %cp0 unwind to caller
}

; 4. Dynamic stack realignment must cleanly fall back to an outlined cleanup
;    funclet (cannot use direct frame-relative FH4 destructor offsets).
define void @realigned_fallback() personality ptr @__CxxFrameHandler4 {
; ASM-X64-LABEL: realigned_fallback:
; ASM-X64: ?dtor$
; OBJ-X64: StartAddress: realigned_fallback
; OBJ-X64:   Type: Cleanup
entry:
  %w = alloca %struct.Wrapper, align 32
  %a = getelementptr inbounds %struct.Wrapper, ptr %w, i32 0, i32 1
  call void @leaf_ctor(ptr %a, i32 1)
  invoke void @may_throw()
          to label %done unwind label %cleanup

done:
  call void @leaf_dtor(ptr %a)
  ret void

cleanup:
  %cp = cleanuppad within none []
  call void @leaf_dtor(ptr %a) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}
