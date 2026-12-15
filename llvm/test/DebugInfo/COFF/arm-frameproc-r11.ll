; REQUIRES: arm-registered-target
; RUN: llc -mtriple=thumbv7-pc-windows-msvc -filetype=obj %s -o %t.obj
; RUN: llvm-pdbutil dump %t.obj -symbols | FileCheck %s

; Verify S_FRAMEPROC encodes the actual Windows ARM32 frame pointer register
; (ARM_R11 / EncodedFramePtrReg::BasePtr) instead of hardcoding FramePtr (R7).

; CHECK-LABEL: S_GPROC32_ID {{.*}} `arm_fp`
; CHECK: S_FRAMEPROC
; CHECK:   local fp reg = ARM_R11, param fp reg = ARM_R11

declare void @use(ptr)

define void @arm_fp(i32 %n) "frame-pointer"="all" !dbg !6 {
entry:
  %dyn = alloca i8, i32 %n, align 4
  call void @use(ptr %dyn), !dbg !10
  ret void, !dbg !11
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug, enums: !2)
!1 = !DIFile(filename: "arm_fp.c", directory: "C:\\src")
!2 = !{}
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!6 = distinct !DISubprogram(name: "arm_fp", scope: !1, file: !1, line: 1, type: !7, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!7 = !DISubroutineType(types: !8)
!8 = !{null, !5}
!10 = !DILocation(line: 2, column: 3, scope: !6)
!11 = !DILocation(line: 3, column: 1, scope: !6)
