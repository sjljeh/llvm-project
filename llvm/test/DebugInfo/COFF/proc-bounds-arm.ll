; REQUIRES: arm-registered-target
; RUN: llc -mtriple=thumbv7-pc-windows-msvc -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s

; Verify S_GPROC32_ID computes non-zero DbgStart and DbgEnd on Windows ARM32
; even when SEH_EpilogEnd trails the return instruction in the return block.

; CHECK:      GlobalProcIdSym {
; CHECK-NEXT:   Kind: S_GPROC32_ID (0x1147)
; CHECK:        CodeSize: 0x{{[1-9A-F][0-9A-F]*}}
; CHECK-NEXT:   DbgStart: 0x{{[1-9A-F][0-9A-F]*}}
; CHECK-NEXT:   DbgEnd: 0x{{[1-9A-F][0-9A-F]*}}
; CHECK:        DisplayName: arm_framed

declare void @callee(ptr)

define i32 @arm_framed(i32 %x) !dbg !6 {
entry:
  %buf = alloca [16 x i8], align 4
  call void @callee(ptr %buf), !dbg !10
  %r = add i32 %x, 1, !dbg !11
  ret i32 %r, !dbg !12
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, enums: !2)
!1 = !DIFile(filename: "arm_bounds.c", directory: "C:\\src")
!2 = !{}
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!6 = distinct !DISubprogram(name: "arm_framed", scope: !1, file: !1, line: 1, type: !7, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!7 = !DISubroutineType(types: !8)
!8 = !{!5, !5}
!10 = !DILocation(line: 2, column: 3, scope: !6)
!11 = !DILocation(line: 3, column: 3, scope: !6)
!12 = !DILocation(line: 4, column: 3, scope: !6)
