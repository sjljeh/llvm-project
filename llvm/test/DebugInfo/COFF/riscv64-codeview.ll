; RUN: llc -mtriple=riscv64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s

; Verify CodeView emission for Windows RISC-V64:
; - CPUType::RISCV64 (0xFA)
; - S_FRAMEPROC CSRSize == 0
; - 2-bit S_FRAMEPROC base pointer encodings: RISCV64_SP (01), RISCV64_FP (10), RISCV64_S1 (11)
; - Register variables and DEBUG_S_LINES

; CHECK:      Compile3Sym {
; CHECK:        Machine: RISCV64 (0xFA)
; CHECK:      }

; 1) Frameless function -> SP (x2) base pointer, CSRSize = 0, register variable (x10/a0)
; CHECK:      GlobalProcIdSym {
; CHECK:        DisplayName: frameless_fn
; CHECK:      }
; CHECK:      FrameProcSym {
; CHECK:        BytesOfCalleeSavedRegisters: 0x0
; CHECK:        LocalFramePtrReg: RISCV64_X2 (0xC)
; CHECK:        ParamFramePtrReg: RISCV64_X2 (0xC)
; CHECK:      }
; CHECK:      LocalSym {
; CHECK:        VarName: arg_x
; CHECK:      }
; CHECK:      DefRangeRegisterSym {
; CHECK:        Register: RISCV64_X10 (0x14)
; CHECK:      }

; 2) Chained frame-pointer function -> FP (x8/s0) base pointer, CSRSize = 0
; CHECK:      GlobalProcIdSym {
; CHECK:        DisplayName: fp_fn
; CHECK:      }
; CHECK:      FrameProcSym {
; CHECK:        BytesOfCalleeSavedRegisters: 0x0
; CHECK:        LocalFramePtrReg: RISCV64_X8 (0x12)
; CHECK:        ParamFramePtrReg: RISCV64_X8 (0x12)
; CHECK:      }

; 3) Stack-realigned + dynamic alloca function -> Param=FP (x8), Local=S1 (x9)
; CHECK:      GlobalProcIdSym {
; CHECK:        DisplayName: realign_alloca_fn
; CHECK:      }
; CHECK:      FrameProcSym {
; CHECK:        BytesOfCalleeSavedRegisters: 0x0
; CHECK:        HasAlloca (0x1)
; CHECK:        LocalFramePtrReg: RISCV64_X9 (0x13)
; CHECK:        ParamFramePtrReg: RISCV64_X8 (0x12)
; CHECK:      }

; CHECK:      FunctionLineTable [
; CHECK:        LinkageName: frameless_fn

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-p:64:64-i64:64-i128:128-n32:64-S128"
target triple = "riscv64-pc-windows-msvc"

declare void @sink(ptr)

define dso_local i32 @frameless_fn(i32 %x) !dbg !7 {
entry:
    #dbg_value(i32 %x, !25, !DIExpression(), !12)
  %slot = alloca i32, align 4
  store i32 %x, ptr %slot, align 4, !dbg !12
    #dbg_declare(ptr %slot, !11, !DIExpression(), !12)
  %v = load volatile i32, ptr %slot, align 4, !dbg !13
  ret i32 %v, !dbg !13
}

define dso_local i32 @fp_fn(i32 %x) #0 !dbg !14 {
entry:
  %slot = alloca i32, align 4
  store i32 %x, ptr %slot, align 4, !dbg !16
    #dbg_declare(ptr %slot, !15, !DIExpression(), !16)
  call void @sink(ptr %slot), !dbg !17
  %v = load i32, ptr %slot, align 4, !dbg !18
  ret i32 %v, !dbg !18
}

define dso_local void @realign_alloca_fn(i64 %n) #0 !dbg !19 {
entry:
  %aligned = alloca [16 x i32], align 64
    #dbg_declare(ptr %aligned, !20, !DIExpression(), !21)
  %dyn = alloca i8, i64 %n, align 16
  call void @sink(ptr %aligned), !dbg !22
  call void @sink(ptr %dyn), !dbg !23
  ret void, !dbg !24
}

attributes #0 = { "frame-pointer"="all" }

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "cv.c", directory: "C:\\src")
!2 = !{i32 2, !"CodeView", i32 1}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = !{i32 1, !"wchar_size", i32 2}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!6 = !DISubroutineType(types: !{!5, !5})
!7 = distinct !DISubprogram(name: "frameless_fn", scope: !1, file: !1, line: 1, type: !6, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0)
!11 = !DILocalVariable(name: "slot", scope: !7, file: !1, line: 2, type: !5)
!12 = !DILocation(line: 2, column: 3, scope: !7)
!13 = !DILocation(line: 3, column: 3, scope: !7)
!14 = distinct !DISubprogram(name: "fp_fn", scope: !1, file: !1, line: 6, type: !6, scopeLine: 6, spFlags: DISPFlagDefinition, unit: !0)
!15 = !DILocalVariable(name: "slot", scope: !14, file: !1, line: 7, type: !5)
!16 = !DILocation(line: 7, column: 3, scope: !14)
!17 = !DILocation(line: 8, column: 3, scope: !14)
!18 = !DILocation(line: 9, column: 3, scope: !14)
!19 = distinct !DISubprogram(name: "realign_alloca_fn", scope: !1, file: !1, line: 12, type: !6, scopeLine: 12, spFlags: DISPFlagDefinition, unit: !0)
!20 = !DILocalVariable(name: "aligned", scope: !19, file: !1, line: 13, type: !5)
!21 = !DILocation(line: 13, column: 3, scope: !19)
!22 = !DILocation(line: 14, column: 3, scope: !19)
!23 = !DILocation(line: 15, column: 3, scope: !19)
!24 = !DILocation(line: 16, column: 3, scope: !19)
!25 = !DILocalVariable(name: "arg_x", arg: 1, scope: !7, file: !1, line: 1, type: !5)
