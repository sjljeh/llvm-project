; REQUIRES: ia64-registered-target
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -filetype=obj < %s -o %t2.obj
; RUN: llvm-readobj --codeview %t2.obj | FileCheck --check-prefix=IT2 %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium1 -filetype=obj < %s -o %t1.obj
; RUN: llvm-readobj --codeview %t1.obj | FileCheck --check-prefix=IT1 %s

; IT2: Machine: Ia64_2 (0x81)
; IT2: FrameProcSym {
; IT2: LocalFramePtrReg: IA64_NOREG (0x0)
; IT2: ParamFramePtrReg: IA64_NOREG (0x0)
; IT2: Type: int (0x74)
; IT2: DefRangeRegisterRelSym {
; IT2: BaseRegister: IA64_GR12 (0x40C)
; IT2-NOT: DefRangeFramePointerRelSym
; IT2: Type: char8_t (0x7C)

; IT1: Machine: Ia64 (0x80)
; IT1: FrameProcSym {
; IT1: LocalFramePtrReg: IA64_NOREG (0x0)
; IT1: ParamFramePtrReg: IA64_NOREG (0x0)
; IT1: DefRangeRegisterRelSym {
; IT1: BaseRegister: IA64_GR12 (0x40C)
; IT1-NOT: DefRangeFramePointerRelSym

define i32 @cv_frame_test(i32 %a, i8 %u8) !dbg !7 {
entry:
  %slot = alloca i32, align 4
  %u8slot = alloca i8, align 1
  store i32 %a, ptr %slot, align 4
  store i8 %u8, ptr %u8slot, align 1
  #dbg_declare(ptr %slot, !13, !DIExpression(), !16)
  #dbg_declare(ptr %u8slot, !14, !DIExpression(), !16)
  %v = load i32, ptr %slot, align 4, !dbg !16
  ret i32 %v, !dbg !16
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_20, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "cv_test.cpp", directory: ".")
!2 = !{i32 2, !"CodeView", i32 1}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!7 = distinct !DISubprogram(name: "cv_frame_test", scope: !1, file: !1, line: 1, type: !8, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0)
!8 = !DISubroutineType(types: !9)
!9 = !{!10, !10, !11}
!10 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!11 = !DIBasicType(name: "char8_t", size: 8, encoding: DW_ATE_UTF)
!12 = !DIDerivedType(tag: DW_TAG_atomic_type, baseType: !10)
!13 = !DILocalVariable(name: "atomic_slot", scope: !7, file: !1, line: 2, type: !12)
!14 = !DILocalVariable(name: "utf8_slot", scope: !7, file: !1, line: 3, type: !11)
!16 = !DILocation(line: 4, column: 3, scope: !7)
