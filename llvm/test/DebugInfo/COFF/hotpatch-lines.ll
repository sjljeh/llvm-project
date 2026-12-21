; RUN: llc -mtriple=i686-pc-windows-msvc -O0 -filetype=obj < %s -o %t32.obj
; RUN: llvm-readobj --codeview %t32.obj | FileCheck %s --check-prefix=X86
; RUN: llc -mtriple=x86_64-pc-windows-msvc -O0 -filetype=obj < %s -o %t64.obj
; RUN: llvm-readobj --codeview %t64.obj | FileCheck %s --check-prefix=X64

; Verify that "patchable-function"="prologue-short-redirect" (/hotpatch) and
; "patchable-function-entry" mark their prologue patchable pseudo-instructions
; as FrameSetup so CodeView line tables emit the first body statement line
; after the prologue (aligned with DbgStart and S_DEFRANGE) instead of at +0x0.

; X86:        Kind: S_GPROC32_ID
; X86:        DbgStart: 0x[[X86_START:[1-9A-F][0-9A-F]*]]
; X86:        DisplayName: hotpatch_fn
; X86:        Kind: S_GPROC32_ID
; X86:        DbgStart: 0x[[X86_ENTRY_START:[1-9A-F][0-9A-F]*]]
; X86:        DisplayName: entry_nop_fn
; X86-LABEL:  FunctionLineTable [
; X86-NEXT:     LinkageName: _hotpatch_fn
; X86:          +0x0 [
; X86-NEXT:       LineNumberStart: 1
; X86:          +0x[[X86_START]] [
; X86-NEXT:       LineNumberStart: 2
; X86-LABEL:  FunctionLineTable [
; X86-NEXT:     LinkageName: _entry_nop_fn
; X86:          +0x0 [
; X86-NEXT:       LineNumberStart: 5
; X86:          +0x[[X86_ENTRY_START]] [
; X86-NEXT:       LineNumberStart: 6

; X64:        Kind: S_GPROC32_ID
; X64:        DbgStart: 0x[[X64_START:[1-9A-F][0-9A-F]*]]
; X64:        DisplayName: hotpatch_fn
; X64:        Kind: S_GPROC32_ID
; X64:        DbgStart: 0x[[X64_ENTRY_START:[1-9A-F][0-9A-F]*]]
; X64:        DisplayName: entry_nop_fn
; X64-LABEL:  FunctionLineTable [
; X64-NEXT:     LinkageName: hotpatch_fn
; X64:          +0x0 [
; X64-NEXT:       LineNumberStart: 1
; X64:          +0x[[X64_START]] [
; X64-NEXT:       LineNumberStart: 2
; X64-LABEL:  FunctionLineTable [
; X64-NEXT:     LinkageName: entry_nop_fn
; X64:          +0x0 [
; X64-NEXT:       LineNumberStart: 5
; X64:          +0x[[X64_ENTRY_START]] [
; X64-NEXT:       LineNumberStart: 6

define i32 @hotpatch_fn(i32 %a, i32 %b) #0 !dbg !10 {
entry:
  %a.addr = alloca i32, align 4
  %b.addr = alloca i32, align 4
  %c = alloca i32, align 4
  store i32 %a, ptr %a.addr, align 4
  store i32 %b, ptr %b.addr, align 4
  %0 = load i32, ptr %a.addr, align 4, !dbg !14
  %1 = load i32, ptr %b.addr, align 4, !dbg !14
  %add = add nsw i32 %0, %1, !dbg !14
  store i32 %add, ptr %c, align 4, !dbg !14
  %2 = load i32, ptr %c, align 4, !dbg !15
  %mul = shl nsw i32 %2, 1, !dbg !15
  ret i32 %mul, !dbg !15
}

define i32 @entry_nop_fn(i32 %x) #1 !dbg !20 {
entry:
  %x.addr = alloca i32, align 4
  store i32 %x, ptr %x.addr, align 4
  %0 = load i32, ptr %x.addr, align 4, !dbg !24
  %add = add nsw i32 %0, 1, !dbg !24
  ret i32 %add, !dbg !24
}

attributes #0 = { "frame-pointer"="all" "patchable-function"="prologue-short-redirect" }
attributes #1 = { "frame-pointer"="all" "patchable-function-entry"="2" }

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug, enums: !2)
!1 = !DIFile(filename: "hotpatch.c", directory: "C:\\src")
!2 = !{}
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!10 = distinct !DISubprogram(name: "hotpatch_fn", scope: !1, file: !1, line: 1, type: !11, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!11 = !DISubroutineType(types: !12)
!12 = !{!5, !5, !5}
!14 = !DILocation(line: 2, scope: !10)
!15 = !DILocation(line: 3, scope: !10)
!20 = distinct !DISubprogram(name: "entry_nop_fn", scope: !1, file: !1, line: 5, type: !21, scopeLine: 5, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!21 = !DISubroutineType(types: !22)
!22 = !{!5, !5}
!24 = !DILocation(line: 6, scope: !20)
