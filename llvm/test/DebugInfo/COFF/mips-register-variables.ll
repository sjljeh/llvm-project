; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s --check-prefixes=CHECK,AFGR64
; RUN: llc -mtriple=mipsel-pc-windows-msvc -mcpu=r4000 -mattr=+fp64 -O2 -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s --check-prefixes=CHECK,FGR64

; Verify CodeView register mapping for MIPS register-allocated double (AFGR64
; D0..D15 and FGR64 D0_64..D31_64), float (F0..F31), int, and 64-bit integer
; variables under optimization without crashing on unknown CodeView registers.

define dso_local double @add_double(double %a, double %b) !dbg !10 {
entry:
    #dbg_value(double %a, !15, !DIExpression(), !18)
    #dbg_value(double %b, !16, !DIExpression(), !18)
  %sum = fadd double %a, %b, !dbg !19
    #dbg_value(double %sum, !17, !DIExpression(), !19)
  ret double %sum, !dbg !20
}

define dso_local float @add_float(float %x, float %y) !dbg !21 {
entry:
    #dbg_value(float %x, !25, !DIExpression(), !27)
    #dbg_value(float %y, !26, !DIExpression(), !27)
  %res = fadd float %x, %y, !dbg !28
  ret float %res, !dbg !29
}

define dso_local i32 @add_int(i32 %u, i32 %v) !dbg !30 {
entry:
    #dbg_value(i32 %u, !34, !DIExpression(), !36)
    #dbg_value(i32 %v, !35, !DIExpression(), !36)
  %res = add nsw i32 %u, %v, !dbg !37
  ret i32 %res, !dbg !38
}

; CHECK:      GlobalProcIdSym {
; CHECK:        DisplayName: add_double
; CHECK:      LocalSym {
; CHECK:        VarName: a
; CHECK-NEXT: }
; CHECK-NEXT: DefRangeRegisterSym {
; CHECK-NEXT:   Kind: S_DEFRANGE_REGISTER
; AFGR64-NEXT:  Register: MIPS_F12 (0x48)
; FGR64-NEXT:   Register: MIPS_F12 (0x48)
; CHECK:      LocalSym {
; CHECK:        VarName: b
; CHECK-NEXT: }
; CHECK-NEXT: DefRangeRegisterSym {
; CHECK-NEXT:   Kind: S_DEFRANGE_REGISTER
; AFGR64-NEXT:  Register: MIPS_F14 (0x4A)
; FGR64-NEXT:   Register: MIPS_F14 (0x4A)
; CHECK:      LocalSym {
; CHECK:        VarName: sum
; CHECK-NEXT: }
; CHECK-NEXT: DefRangeRegisterSym {
; CHECK-NEXT:   Kind: S_DEFRANGE_REGISTER
; CHECK-NEXT:   Register: MIPS_F0 (0x3C)

; CHECK:      GlobalProcIdSym {
; CHECK:        DisplayName: add_float
; CHECK:      LocalSym {
; CHECK:        VarName: x
; CHECK-NEXT: }
; CHECK-NEXT: DefRangeRegisterSym {
; CHECK-NEXT:   Kind: S_DEFRANGE_REGISTER
; CHECK-NEXT:   Register: MIPS_F12 (0x48)

; CHECK:      GlobalProcIdSym {
; CHECK:        DisplayName: add_int
; CHECK:      LocalSym {
; CHECK:        VarName: u
; CHECK-NEXT: }
; CHECK-NEXT: DefRangeRegisterSym {
; CHECK-NEXT:   Kind: S_DEFRANGE_REGISTER
; CHECK-NEXT:   Register: MIPS_A0 (0xE)

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3}

!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "mips_cv.c", directory: ".")
!2 = !{i32 2, !"CodeView", i32 1}
!3 = !{i32 2, !"Debug Info Version", i32 3}

!10 = distinct !DISubprogram(name: "add_double", scope: !1, file: !1, line: 1, type: !11, scopeLine: 1, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !14)
!11 = !DISubroutineType(types: !12)
!12 = !{!13, !13, !13}
!13 = !DIBasicType(name: "double", size: 64, encoding: DW_ATE_float)
!14 = !{!15, !16, !17}
!15 = !DILocalVariable(name: "a", arg: 1, scope: !10, file: !1, line: 1, type: !13)
!16 = !DILocalVariable(name: "b", arg: 2, scope: !10, file: !1, line: 1, type: !13)
!17 = !DILocalVariable(name: "sum", scope: !10, file: !1, line: 2, type: !13)
!18 = !DILocation(line: 1, scope: !10)
!19 = !DILocation(line: 2, scope: !10)
!20 = !DILocation(line: 3, scope: !10)

!21 = distinct !DISubprogram(name: "add_float", scope: !1, file: !1, line: 5, type: !22, scopeLine: 5, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !24)
!22 = !DISubroutineType(types: !23)
!23 = !{!230, !230, !230}
!230 = !DIBasicType(name: "float", size: 32, encoding: DW_ATE_float)
!24 = !{!25, !26}
!25 = !DILocalVariable(name: "x", arg: 1, scope: !21, file: !1, line: 5, type: !230)
!26 = !DILocalVariable(name: "y", arg: 2, scope: !21, file: !1, line: 5, type: !230)
!27 = !DILocation(line: 5, scope: !21)
!28 = !DILocation(line: 6, scope: !21)
!29 = !DILocation(line: 7, scope: !21)

!30 = distinct !DISubprogram(name: "add_int", scope: !1, file: !1, line: 9, type: !31, scopeLine: 9, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !33)
!31 = !DISubroutineType(types: !32)
!32 = !{!320, !320, !320}
!320 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!33 = !{!34, !35}
!34 = !DILocalVariable(name: "u", arg: 1, scope: !30, file: !1, line: 9, type: !320)
!35 = !DILocalVariable(name: "v", arg: 2, scope: !30, file: !1, line: 9, type: !320)
!36 = !DILocation(line: 9, scope: !30)
!37 = !DILocation(line: 10, scope: !30)
!38 = !DILocation(line: 11, scope: !30)
