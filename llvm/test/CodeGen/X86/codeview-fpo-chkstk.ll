; RUN: llc -mtriple=i686-pc-windows-msvc < %s | FileCheck %s
; RUN: llc -mtriple=i686-pc-windows-msvc -filetype=obj < %s -o %t.obj

; Verify 32-bit x86 __chkstk prologues emit matching .cv_fpo_stackalloc and
; .cv_fpo_endprologue directives both when EAX is dead and when EAX is live
; (requiring a PUSH32r EAX before MOV32ri EAX, NumBytes-4).

declare void @use(ptr)
declare void @use2(ptr, i32)

define void @fpo_chkstk() !dbg !4 {
; CHECK-LABEL: _fpo_chkstk:
; CHECK:       .cv_fpo_proc _fpo_chkstk 0
; CHECK:       movl $8192, %eax
; CHECK-NEXT:  calll __chkstk
; CHECK-NEXT:  .cv_fpo_stackalloc 8192
; CHECK-NEXT:  .cv_fpo_endprologue
  %buf = alloca [8192 x i8], align 4
  call void @use(ptr %buf)
  ret void
}

define void @fpo_chkstk_eax_live(i32 inreg %x) !dbg !7 {
; CHECK-LABEL: _fpo_chkstk_eax_live:
; CHECK:       .cv_fpo_proc _fpo_chkstk_eax_live 0
; CHECK:       pushl %eax
; CHECK-NEXT:  .cv_fpo_stackalloc 4
; CHECK-NEXT:  movl $8188, %eax
; CHECK-NEXT:  calll __chkstk
; CHECK-NEXT:  .cv_fpo_stackalloc 8188
; CHECK-NEXT:  movl 8188(%esp), %eax
; CHECK-NEXT:  .cv_fpo_endprologue
  %buf = alloca [8192 x i8], align 4
  call void @use2(ptr %buf, i32 %x)
  ret void
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3}
!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "t.c", directory: ".")
!2 = !{i32 2, !"CodeView", i32 1}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = distinct !DISubprogram(name: "fpo_chkstk", scope: !1, file: !1, line: 1, type: !5, spFlags: DISPFlagDefinition, unit: !0)
!5 = !DISubroutineType(types: !6)
!6 = !{null}
!7 = distinct !DISubprogram(name: "fpo_chkstk_eax_live", scope: !1, file: !1, line: 6, type: !5, spFlags: DISPFlagDefinition, unit: !0)
