; REQUIRES: arm-registered-target
; RUN: llc -mtriple=thumbv7-pc-windows-msvc -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s

; Verify that R11-relative local variables on Windows ARM32 keep ARM_R11 (21)
; as their base register and are not erroneously remapped to x86 VFRAME (0x7536)
; due to RegisterId::ESP == RegisterId::ARM_R11 == 21.

; CHECK:      LocalSym {
; CHECK:        VarName: local_var
; CHECK-NEXT: }
; CHECK-NEXT: DefRangeRegisterRelSym {
; CHECK-NEXT:   Kind: S_DEFRANGE_REGISTER_REL (0x1145)
; CHECK-NEXT:   BaseRegister: ARM_R11 (0x15)
; CHECK-NOT:    VFRAME

declare void @use(ptr)

define void @arm_r11_local(i32 %n) "frame-pointer"="all" !dbg !6 {
entry:
  %local = alloca i32, align 4
  %dyn = alloca i8, i32 %n, align 4
    #dbg_declare(ptr %local, !10, !DIExpression(), !11)
  store i32 %n, ptr %local, align 4, !dbg !11
  call void @use(ptr %local), !dbg !12
  call void @use(ptr %dyn), !dbg !12
  ret void, !dbg !13
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug, enums: !2)
!1 = !DIFile(filename: "arm_r11.c", directory: "C:\\src")
!2 = !{}
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!6 = distinct !DISubprogram(name: "arm_r11_local", scope: !1, file: !1, line: 1, type: !7, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !9)
!7 = !DISubroutineType(types: !8)
!8 = !{null, !5}
!9 = !{!10}
!10 = !DILocalVariable(name: "local_var", scope: !6, file: !1, line: 2, type: !5)
!11 = !DILocation(line: 2, column: 7, scope: !6)
!12 = !DILocation(line: 3, column: 3, scope: !6)
!13 = !DILocation(line: 4, column: 1, scope: !6)
