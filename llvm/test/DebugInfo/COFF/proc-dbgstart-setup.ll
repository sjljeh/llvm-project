; RUN: split-file %s %t
; RUN: llc -mtriple=i686-pc-windows-msvc -O0 -filetype=obj < %t/x86.ll -o %t32.obj
; RUN: llvm-pdbutil dump -symbols %t32.obj | FileCheck %s --check-prefix=X86
; RUN: llc -mtriple=x86_64-pc-windows-msvc -O0 -filetype=obj < %t/x64.ll -o %t64.obj
; RUN: llvm-pdbutil dump -symbols %t64.obj | FileCheck %s --check-prefix=X64

; Verify S_GPROC32_ID DbgStart advances past compiler-generated prologue setup
; without debug locations (i386 FS:[0] SEH/C++ EH registration and parameter
; spills) so DbgStart matches the start of S_DEFRANGE_FRAMEPOINTER_REL and
; dbghelp.dll does not report SYMFLAG_NULL on entry breakpoints.

; X86-LABEL: S_GPROC32_ID [size = {{[0-9]+}}] `seh_x86`
; X86:       debug start = [[SEH32_START:[0-9]+]], debug end = {{[0-9]+}},
; X86:       S_LOCAL {{.*}} `a`
; X86-NEXT:  type=0x0074 (int), flags = param
; X86-NEXT:  S_DEFRANGE_FRAMEPOINTER_REL
; X86-NEXT:  offset = {{[-0-9]+}}, range = [0000:{{0*}}[[SEH32_START]],

; X86-LABEL: S_GPROC32_ID [size = {{[0-9]+}}] `cxx_no_alloca`
; X86:       debug start = {{[3-9][0-9]}}, debug end = {{[0-9]+}},

; X64-LABEL: S_GPROC32_ID [size = {{[0-9]+}}] `seh_x64`
; X64:       debug start = [[SEH64_START:[0-9]+]], debug end = {{[0-9]+}},
; X64:       S_LOCAL {{.*}} `a`
; X64-NEXT:  type=0x0074 (int), flags = param
; X64-NEXT:  S_DEFRANGE_FRAMEPOINTER_REL
; X64-NEXT:  offset = {{[-0-9]+}}, range = [0000:{{0*}}[[SEH64_START]],

;--- x86.ll
declare void @may_throw(i32)
declare i32 @_except_handler3(...)
declare i32 @__CxxFrameHandler3(...)
declare void @llvm.dbg.declare(metadata, metadata, metadata)

define i32 @seh_x86(i32 %a) personality ptr @_except_handler3 !dbg !10 {
entry:
  %a.addr = alloca i32, align 4
  store i32 %a, ptr %a.addr, align 4
  call void @llvm.dbg.declare(metadata ptr %a.addr, metadata !13, metadata !DIExpression()), !dbg !14
  %0 = load i32, ptr %a.addr, align 4, !dbg !15
  invoke void @may_throw(i32 %0)
      to label %done unwind label %catch.dispatch, !dbg !15

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller, !dbg !15

catch:
  %cp = catchpad within %cs [ptr @filter], !dbg !15
  catchret from %cp to label %done, !dbg !15

done:
  %1 = load i32, ptr %a.addr, align 4, !dbg !16
  ret i32 %1, !dbg !16
}

define internal i32 @filter() {
entry:
  ret i32 1
}

define void @cxx_no_alloca() personality ptr @__CxxFrameHandler3 !dbg !17 {
entry:
  invoke void @may_throw(i32 0)
      to label %done unwind label %catch.dispatch, !dbg !18

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller, !dbg !18

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null], !dbg !18
  catchret from %cp to label %done, !dbg !18

done:
  ret void, !dbg !19
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug, enums: !2)
!1 = !DIFile(filename: "t.cpp", directory: "C:\\src")
!2 = !{}
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!10 = distinct !DISubprogram(name: "seh_x86", scope: !1, file: !1, line: 1, type: !11, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!11 = !DISubroutineType(types: !12)
!12 = !{!5, !5}
!13 = !DILocalVariable(name: "a", arg: 1, scope: !10, file: !1, line: 1, type: !5)
!14 = !DILocation(line: 1, scope: !10)
!15 = !DILocation(line: 2, scope: !10)
!16 = !DILocation(line: 3, scope: !10)
!17 = distinct !DISubprogram(name: "cxx_no_alloca", scope: !1, file: !1, line: 5, type: !20, scopeLine: 5, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!18 = !DILocation(line: 6, scope: !17)
!19 = !DILocation(line: 7, scope: !17)
!20 = !DISubroutineType(types: !21)
!21 = !{null}

;--- x64.ll
declare void @may_throw(i32)
declare i32 @__C_specific_handler(...)
declare void @llvm.dbg.declare(metadata, metadata, metadata)

define i32 @seh_x64(i32 %a) personality ptr @__C_specific_handler !dbg !10 {
entry:
  %a.addr = alloca i32, align 4
  store i32 %a, ptr %a.addr, align 4
  call void @llvm.dbg.declare(metadata ptr %a.addr, metadata !13, metadata !DIExpression()), !dbg !14
  %0 = load i32, ptr %a.addr, align 4, !dbg !15
  invoke void @may_throw(i32 %0)
      to label %done unwind label %catch.dispatch, !dbg !15

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller, !dbg !15

catch:
  %cp = catchpad within %cs [ptr @filter], !dbg !15
  catchret from %cp to label %done, !dbg !15

done:
  %1 = load i32, ptr %a.addr, align 4, !dbg !16
  ret i32 %1, !dbg !16
}

define internal i32 @filter() {
entry:
  ret i32 1
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug, enums: !2)
!1 = !DIFile(filename: "t.cpp", directory: "C:\\src")
!2 = !{}
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!10 = distinct !DISubprogram(name: "seh_x64", scope: !1, file: !1, line: 1, type: !11, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!11 = !DISubroutineType(types: !12)
!12 = !{!5, !5}
!13 = !DILocalVariable(name: "a", arg: 1, scope: !10, file: !1, line: 1, type: !5)
!14 = !DILocation(line: 1, scope: !10)
!15 = !DILocation(line: 2, scope: !10)
!16 = !DILocation(line: 3, scope: !10)
