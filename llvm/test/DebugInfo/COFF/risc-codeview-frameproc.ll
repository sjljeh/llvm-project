; RUN: llc -mtriple=alpha-pc-windows-msvc -filetype=obj < %s -o %t-alpha32.obj
; RUN: llvm-readobj --codeview %t-alpha32.obj | FileCheck --check-prefix=ALPHA %s
; RUN: llc -mtriple=alpha64-pc-windows-msvc -filetype=obj < %s -o %t-alpha64.obj
; RUN: llvm-readobj --codeview %t-alpha64.obj | FileCheck --check-prefix=ALPHA %s
; RUN: llc -mtriple=mipsel-pc-windows-msvc -filetype=obj < %s -o %t-mips.obj
; RUN: llvm-readobj --codeview %t-mips.obj | FileCheck --check-prefix=MIPS %s
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -filetype=obj < %s -o %t-ppc.obj
; RUN: llvm-readobj --codeview %t-ppc.obj | FileCheck --check-prefix=PPC %s

; Verify CodeView S_FRAMEPROC frame-pointer register encoding/decoding and
; S_DEFRANGE_FRAMEPOINTER_REL emission for Windows Alpha, MIPS, and PowerPC,
; plus CallingConvention::PpcCall (0xF) for Windows PowerPC.

; ALPHA: Procedure (
; ALPHA: CallingConvention: NearC (0x0)
; ALPHA: FrameProcSym {
; ALPHA: LocalFramePtrReg: ALPHA_SP (0x48)
; ALPHA: ParamFramePtrReg: ALPHA_SP (0x48)
; ALPHA: DefRangeFramePointerRelSym {

; MIPS: Procedure (
; MIPS: CallingConvention: NearC (0x0)
; MIPS: FrameProcSym {
; MIPS: LocalFramePtrReg: MIPS_SP (0x27)
; MIPS: ParamFramePtrReg: MIPS_SP (0x27)
; MIPS: DefRangeFramePointerRelSym {

; PPC: Procedure (
; PPC: CallingConvention: PpcCall (0xF)
; PPC: FrameProcSym {
; PPC: LocalFramePtrReg: PPC_GPR1 (0x2)
; PPC: ParamFramePtrReg: PPC_GPR1 (0x2)
; PPC: DefRangeFramePointerRelSym {

define i32 @cv_frame_test(i32 %a) !dbg !7 {
entry:
  %slot = alloca i32, align 4
  store i32 %a, ptr %slot, align 4
  #dbg_declare(ptr %slot, !12, !DIExpression(), !13)
  %v = load i32, ptr %slot, align 4, !dbg !13
  ret i32 %v, !dbg !13
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3}

!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "cv_frame.c", directory: ".")
!2 = !{i32 2, !"CodeView", i32 1}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!7 = distinct !DISubprogram(name: "cv_frame_test", scope: !1, file: !1, line: 1, type: !8, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0)
!8 = !DISubroutineType(types: !9)
!9 = !{!10, !10}
!10 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!12 = !DILocalVariable(name: "local_x", scope: !7, file: !1, line: 2, type: !10)
!13 = !DILocation(line: 3, column: 3, scope: !7)
