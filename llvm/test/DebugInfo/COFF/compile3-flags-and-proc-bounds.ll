; RUN: llc -mtriple=x86_64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s

; Verify:
; 1. S_COMPILE3 sets both SecurityChecks (0x2000) and HotPatch (0x4000) on x64
;    when any defined function in the module uses stack protector.
; 2. S_GPROC32_ID emits non-zero DbgStart (after prologue) and DbgEnd (before
;    epilogue) for functions with a prologue, and DbgStart=0 / DbgEnd=ret_off
;    for leaf functions without a prologue.

; CHECK:      Compile3Sym {
; CHECK-NEXT:   Kind: S_COMPILE3 (0x113C)
; CHECK-NEXT:   Language: Cpp (0x1)
; CHECK-NEXT:   Flags [ (0x6000)
; CHECK-NEXT:     HotPatch (0x4000)
; CHECK-NEXT:     SecurityChecks (0x2000)
; CHECK-NEXT:   ]
; CHECK-NEXT:   Machine: X64 (0xD0)

; CHECK:      GlobalProcIdSym {
; CHECK-NEXT:   Kind: S_GPROC32_ID (0x1147)
; CHECK:        CodeSize: 0x{{[1-9A-F][0-9A-F]*}}
; CHECK-NEXT:   DbgStart: 0x{{[1-9A-F][0-9A-F]*}}
; CHECK-NEXT:   DbgEnd: 0x{{[1-9A-F][0-9A-F]*}}
; CHECK:        DisplayName: with_frame

; CHECK:      GlobalProcIdSym {
; CHECK-NEXT:   Kind: S_GPROC32_ID (0x1147)
; CHECK:        CodeSize: 0x{{[1-9A-F][0-9A-F]*}}
; CHECK-NEXT:   DbgStart: 0x0
; CHECK-NEXT:   DbgEnd: 0x{{[1-9A-F][0-9A-F]*}}
; CHECK:        DisplayName: leaf_add

declare void @use(ptr)

define i32 @with_frame(i32 %x) sspstrong !dbg !6 {
entry:
  %buf = alloca [32 x i8], align 16
  call void @use(ptr %buf), !dbg !10
  %r = add i32 %x, 1, !dbg !11
  ret i32 %r, !dbg !12
}

define i32 @leaf_add(i32 %a, i32 %b) !dbg !13 {
entry:
  %r = add i32 %a, %b, !dbg !14
  ret i32 %r, !dbg !15
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !1, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, enums: !2)
!1 = !DIFile(filename: "test.cpp", directory: "C:\\src")
!2 = !{}
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!6 = distinct !DISubprogram(name: "with_frame", scope: !1, file: !1, line: 1, type: !7, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!7 = !DISubroutineType(types: !8)
!8 = !{!5, !5}
!10 = !DILocation(line: 2, column: 3, scope: !6)
!11 = !DILocation(line: 3, column: 3, scope: !6)
!12 = !DILocation(line: 4, column: 3, scope: !6)
!13 = distinct !DISubprogram(name: "leaf_add", scope: !1, file: !1, line: 6, type: !16, scopeLine: 6, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!14 = !DILocation(line: 7, column: 3, scope: !13)
!15 = !DILocation(line: 8, column: 3, scope: !13)
!16 = !DISubroutineType(types: !17)
!17 = !{!5, !5, !5}
