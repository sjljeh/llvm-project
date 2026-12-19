; RUN: llc -mtriple=x86_64-pc-windows-gnu -O2 -tail-merge-threshold=0 < %s | FileCheck %s
; RUN: llc -mtriple=aarch64-pc-windows-gnu -O2 -filetype=obj %s -o %t.a64.obj
; RUN: llvm-readobj --unwind %t.a64.obj | FileCheck %s --check-prefix=A64

; When a function with Itanium SEH (__gxx_personality_seh0)
; splits into multiple .xdata segments (e.g. >7 epilogs on X64 Unwind V3 or
; >1 MiB on ARM64), WinException must emit GCC_except_table inside
; `.seh_handlerdata` BEFORE `.seh_endproc`, NOT after `.seh_endproc` (where
; MCWin64EH has already flushed Segment 1+ .xdata right after Segment 0's
; ExceptionHandler RVA, corrupting the LSDA).

declare i32 @__gxx_personality_seh0(...)
declare void @f1()
declare void @f2()

define i32 @v3_multiseg_itanium_lsda(i32 %x) uwtable personality ptr @__gxx_personality_seh0 {
entry:
  switch i32 %x, label %def [
    i32 0, label %r0
    i32 1, label %r1
    i32 2, label %r2
    i32 3, label %r3
    i32 4, label %r4
    i32 5, label %r5
    i32 6, label %r6
    i32 7, label %r7
    i32 8, label %r8
  ]
r0: invoke void @f1() to label %r0e unwind label %lpad
r0e: ret i32 0
r1: invoke void @f2() to label %r1e unwind label %lpad
r1e: ret i32 1
r2: invoke void @f1() to label %r2e unwind label %lpad
r2e: ret i32 2
r3: invoke void @f2() to label %r3e unwind label %lpad
r3e: ret i32 3
r4: invoke void @f1() to label %r4e unwind label %lpad
r4e: ret i32 4
r5: invoke void @f2() to label %r5e unwind label %lpad
r5e: ret i32 5
r6: invoke void @f1() to label %r6e unwind label %lpad
r6e: ret i32 6
r7: invoke void @f2() to label %r7e unwind label %lpad
r7e: ret i32 7
r8: invoke void @f1() to label %r8e unwind label %lpad
r8e: ret i32 8
def: ret i32 -1
lpad:
  %lp = landingpad { ptr, i32 }
          catch ptr null
  ret i32 -2
}

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"winx64-eh-unwind", i32 3}

; GCC_except_table0 MUST appear after `.seh_handlerdata` and BEFORE `.seh_endproc`!
; CHECK: .seh_handlerdata
; CHECK-NOT: .seh_endproc
; CHECK: GCC_except_table0:
; CHECK: .seh_endproc

define i32 @a64_multiseg_itanium_lsda() uwtable personality ptr @__gxx_personality_seh0 {
entry:
  invoke void @f1() to label %cont unwind label %lpad
cont:
  call void asm sideeffect ".space 0x110000, 0", ""()
  ret i32 0
lpad:
  %lp = landingpad { ptr, i32 }
          catch ptr null
  ret i32 -1
}

; On ARM64, both segments of @a64_multiseg_itanium_lsda must carry the identical
; GCC_except_table LSDA parameter immediately after __gxx_personality_seh0
; (not Segment 1's .xdata header word).
; A64:      Function: a64_multiseg_itanium_lsda ({{0x[0-9A-F]+}})
; A64:      FunctionLength: 1048572
; A64:      Routine: __gxx_personality_seh0
; A64-NEXT: Parameter: [[LSDA:0x[0-9A-F]+]]
; A64:      RuntimeFunction {
; A64:      FunctionLength: 65568
; A64:      Routine: __gxx_personality_seh0
; A64-NEXT: Parameter: [[LSDA]]
