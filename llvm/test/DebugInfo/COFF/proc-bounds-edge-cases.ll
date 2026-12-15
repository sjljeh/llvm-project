; REQUIRES: x86-registered-target, arm-registered-target
; RUN: llc -mtriple=x86_64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s --check-prefix=X64
; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O0 -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s --check-prefix=ARM

; 1) Verify noreturn / infinite-loop framed functions emit DbgEnd == CodeSize
;    instead of 0 (preventing DbgStart > DbgEnd).
; 2) Verify dynamic alloca after user code/calls on Windows ARM32 does not drag
;    DbgStart past the user call.

; X64:      GlobalProcIdSym {
; X64-NEXT:   Kind: S_GPROC32_ID (0x1147)
; X64:        CodeSize: [[NR_SIZE:0x[1-9A-F][0-9A-F]*]]
; X64-NEXT:   DbgStart: 0x{{[1-9A-F][0-9A-F]*}}
; X64-NEXT:   DbgEnd: [[NR_SIZE]]
; X64:        DisplayName: noreturn_framed

; X64:      GlobalProcIdSym {
; X64-NEXT:   Kind: S_GPROC32_ID (0x1147)
; X64:        CodeSize: [[INF_SIZE:0x[1-9A-F][0-9A-F]*]]
; X64-NEXT:   DbgStart: 0x{{[1-9A-F][0-9A-F]*}}
; X64-NEXT:   DbgEnd: [[INF_SIZE]]
; X64:        DisplayName: infloop_framed

; ARM:      GlobalProcIdSym {
; ARM-NEXT:   Kind: S_GPROC32_ID (0x1147)
; ARM:        CodeSize: [[ARM_NR_SIZE:0x[1-9A-F][0-9A-F]*]]
; ARM-NEXT:   DbgStart: 0x{{[1-9A-F][0-9A-F]*}}
; ARM-NEXT:   DbgEnd: [[ARM_NR_SIZE]]
; ARM:        DisplayName: noreturn_framed

; ARM:      GlobalProcIdSym {
; ARM-NEXT:   Kind: S_GPROC32_ID (0x1147)
; ARM:        CodeSize: [[ARM_INF_SIZE:0x[1-9A-F][0-9A-F]*]]
; ARM-NEXT:   DbgStart: 0x{{[1-9A-F][0-9A-F]*}}
; ARM-NEXT:   DbgEnd: [[ARM_INF_SIZE]]
; ARM:        DisplayName: infloop_framed

; ARM:      GlobalProcIdSym {
; ARM-NEXT:   Kind: S_GPROC32_ID (0x1147)
; ARM:        CodeSize: 0x{{[1-9A-F][0-9A-F]*}}
; ARM-NEXT:   DbgStart: 0xA
; ARM-NEXT:   DbgEnd: 0x{{[1-9A-F][0-9A-F]*}}
; ARM:        DisplayName: call_then_alloca

declare void @callee(i32)
declare void @abort_fn() noreturn

define void @noreturn_framed(i32 %x) noreturn !dbg !6 {
entry:
  call void @callee(i32 %x), !dbg !10
  call void @abort_fn(), !dbg !11
  unreachable
}

define void @infloop_framed(i32 %x) !dbg !12 {
entry:
  br label %loop
loop:
  call void @callee(i32 %x), !dbg !13
  br label %loop
}

define i32 @call_then_alloca(i32 %n) !dbg !14 {
entry:
  call void @callee(i32 %n), !dbg !15
  %p = alloca i8, i32 %n, align 4, !dbg !16
  %c = trunc i32 %n to i8, !dbg !16
  store volatile i8 %c, ptr %p, !dbg !16
  %v = load volatile i8, ptr %p, !dbg !17
  %r = sext i8 %v to i32, !dbg !17
  ret i32 %r, !dbg !17
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug, enums: !2)
!1 = !DIFile(filename: "bounds_edge.c", directory: "C:\\src")
!2 = !{}
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!6 = distinct !DISubprogram(name: "noreturn_framed", scope: !1, file: !1, line: 1, type: !7, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!7 = !DISubroutineType(types: !8)
!8 = !{null, !5}
!10 = !DILocation(line: 2, column: 3, scope: !6)
!11 = !DILocation(line: 3, column: 3, scope: !6)
!12 = distinct !DISubprogram(name: "infloop_framed", scope: !1, file: !1, line: 6, type: !7, scopeLine: 6, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!13 = !DILocation(line: 7, column: 5, scope: !12)
!14 = distinct !DISubprogram(name: "call_then_alloca", scope: !1, file: !1, line: 10, type: !18, scopeLine: 10, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!15 = !DILocation(line: 11, column: 3, scope: !14)
!16 = !DILocation(line: 12, column: 3, scope: !14)
!17 = !DILocation(line: 13, column: 3, scope: !14)
!18 = !DISubroutineType(types: !19)
!19 = !{!5, !5}
