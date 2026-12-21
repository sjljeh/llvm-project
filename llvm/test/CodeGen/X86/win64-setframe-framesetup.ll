; RUN: llc -mtriple=x86_64-pc-windows-msvc -stop-after=prolog-epilog < %s | FileCheck %s --check-prefix=MIR
; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s --check-prefix=ASM

; Verify that the Win64 prologue LEA/MOV initializing the frame pointer for
; SEH_SetFrame is marked frame-setup so CodeView DbgStart (and DWARF
; prologue_end) does not land before RBP is initialized.

declare void @may_throw()
declare i32 @__C_specific_handler(...)

define i32 @win64_seh_setframe(i32 %a) personality ptr @__C_specific_handler !dbg !6 {
entry:
  %arr = alloca [16 x i32], align 16
  invoke void @may_throw()
      to label %done unwind label %catch.dispatch, !dbg !10

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller, !dbg !10

catch:
  %cp = catchpad within %cs [ptr @filter], !dbg !10
  catchret from %cp to label %done, !dbg !10

done:
  %r = add i32 %a, 1, !dbg !11
  ret i32 %r, !dbg !11
}

define internal i32 @filter() {
entry:
  ret i32 1
}

; MIR-LABEL: name: win64_seh_setframe
; MIR:       frame-setup PUSH64r killed $rbp
; MIR:       $rsp = frame-setup SUB64ri32 $rsp,
; MIR-NEXT:  frame-setup SEH_StackAlloc
; MIR-NEXT:  $rbp = frame-setup LEA64r $rsp,
; MIR-NEXT:  frame-setup SEH_SetFrame
; MIR-NEXT:  frame-setup SEH_EndPrologue

; ASM-LABEL: win64_seh_setframe:
; ASM:       pushq %rbp
; ASM:       leaq {{[0-9]+}}(%rsp), %rbp
; ASM-NEXT:  .seh_setframe %rbp,
; ASM-NEXT:  .seh_endprologue
; ASM-NEXT:  .Lcv_dbg_start0:

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug, enums: !2)
!1 = !DIFile(filename: "t.c", directory: "C:\\src")
!2 = !{}
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!6 = distinct !DISubprogram(name: "win64_seh_setframe", scope: !1, file: !1, line: 1, type: !7, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!7 = !DISubroutineType(types: !8)
!8 = !{!5, !5}
!10 = !DILocation(line: 2, scope: !6)
!11 = !DILocation(line: 3, scope: !6)
