; RUN: llc -mtriple=powerpcle-pc-windows-msvc -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s --check-prefixes=COMMON,CPU601
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=603 -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s --check-prefixes=COMMON,CPU603
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=604 -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s --check-prefixes=COMMON,CPU604
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=750 -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s --check-prefixes=COMMON,CPU604
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=620 -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s --check-prefixes=COMMON,CPU620

; Verify dynamic CodeView CPUType mapping for PowerPC NT targets and ensure
; sub-CR fields (CR0..CR7) are never emitted as CodeView register IDs.

; CPU601: Machine: PPC601 (0x40)
; CPU603: Machine: PPC603 (0x41)
; CPU604: Machine: PPC604 (0x42)
; CPU620: Machine: PPC620 (0x43)
; COMMON-NOT: Register: PPC_CR0
; COMMON-NOT: Register: PPC_CR1
; COMMON-NOT: Register: PPC_CR2
; COMMON-NOT: Register: PPC_CR3
; COMMON-NOT: Register: PPC_CR4
; COMMON-NOT: Register: PPC_CR5
; COMMON-NOT: Register: PPC_CR6
; COMMON-NOT: Register: PPC_CR7

define i32 @cmp_bool(i32 %a, i32 %b) !dbg !7 {
entry:
  %c = icmp slt i32 %a, %b, !dbg !12
    #dbg_value(i1 %c, !11, !DIExpression(), !12)
  %r = zext i1 %c to i32, !dbg !12
  ret i32 %r, !dbg !12
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3}

!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "test.c", directory: ".")
!2 = !{i32 2, !"CodeView", i32 1}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !DIBasicType(name: "bool", size: 8, encoding: DW_ATE_boolean)
!6 = !DISubroutineType(types: !{!4, !4, !4})
!7 = distinct !DISubprogram(name: "cmp_bool", scope: !1, file: !1, line: 1, type: !6, scopeLine: 1, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !{!11})
!11 = !DILocalVariable(name: "c", scope: !7, file: !1, line: 2, type: !5)
!12 = !DILocation(line: 2, scope: !7)
