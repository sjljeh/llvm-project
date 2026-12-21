; RUN: llc -mtriple=x86_64-pc-windows-msvc -filetype=obj %s -o %t.obj
; RUN: llvm-readobj --codeview %t.obj | FileCheck %s

; Static local variables in inline or member functions have linkonce_odr linkage
; and !isLocalToUnit(), but are still function-scoped (DILocalScope) and must be
; emitted as S_LDATA32 / S_LTHREAD32 rather than unqualified global S_GDATA32 /
; S_GTHREAD32 records.

$"?s_inl@?1??inline_fn@@YAHXZ@4HA" = comdat any
$"?s_tls@?1??inline_fn@@YAHXZ@4HA" = comdat any
$"?inline_fn@@YAHXZ" = comdat any

@"?s_inl@?1??inline_fn@@YAHXZ@4HA" = linkonce_odr dso_local global i32 42, comdat, align 4, !dbg !0
@"?s_tls@?1??inline_fn@@YAHXZ@4HA" = linkonce_odr dso_local thread_local global i32 7, comdat, align 4, !dbg !5

define linkonce_odr dso_local i32 @"?inline_fn@@YAHXZ"() comdat !dbg !2 {
  %1 = load i32, ptr @"?s_inl@?1??inline_fn@@YAHXZ@4HA", align 4, !dbg !10
  %2 = load i32, ptr @"?s_tls@?1??inline_fn@@YAHXZ@4HA", align 4, !dbg !10
  %3 = add nsw i32 %1, %2, !dbg !10
  ret i32 %3, !dbg !10
}

!llvm.dbg.cu = !{!7}
!llvm.module.flags = !{!11, !12}

!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "s_inl", linkageName: "?s_inl@?1??inline_fn@@YAHXZ@4HA", scope: !2, file: !3, line: 2, type: !4, isLocal: false, isDefinition: true)
!2 = distinct !DISubprogram(name: "inline_fn", linkageName: "?inline_fn@@YAHXZ", scope: !3, file: !3, line: 1, type: !8, spFlags: DISPFlagDefinition, unit: !7, retainedNodes: !{!0, !5})
!3 = !DIFile(filename: "sloc.cpp", directory: "")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !DIGlobalVariableExpression(var: !6, expr: !DIExpression())
!6 = distinct !DIGlobalVariable(name: "s_tls", linkageName: "?s_tls@?1??inline_fn@@YAHXZ@4HA", scope: !2, file: !3, line: 3, type: !4, isLocal: false, isDefinition: true)
!7 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !3, isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!8 = !DISubroutineType(types: !{!4})
!10 = !DILocation(line: 4, scope: !2)
!11 = !{i32 2, !"CodeView", i32 1}
!12 = !{i32 2, !"Debug Info Version", i32 3}

; CHECK:      GlobalProcIdSym {
; CHECK:        DisplayName: inline_fn
; CHECK:      DataSym {
; CHECK-NEXT:   Kind: S_LDATA32 (0x110C)
; CHECK:        DisplayName: s_inl
; CHECK:      ThreadLocalDataSym {
; CHECK-NEXT:   Kind: S_LTHREAD32 (0x1112)
; CHECK:        DisplayName: s_tls
; CHECK:      ProcEnd {
; CHECK-NOT:  Kind: S_GDATA32
; CHECK-NOT:  Kind: S_GTHREAD32
