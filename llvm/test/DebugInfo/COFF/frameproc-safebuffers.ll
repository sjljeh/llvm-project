; RUN: llc -mtriple=x86_64-pc-windows-msvc -filetype=obj %s -o %t.obj
; RUN: llvm-readobj --codeview %t.obj | FileCheck %s

; Verify S_FRAMEPROC SafeBuffers (0x2000) is set only when the function has the
; "safebuffers" attribute, not merely when stack protection is disabled (/GS-).

define dso_local void @no_gs() !dbg !7 {
  ret void, !dbg !10
}

define dso_local void @with_safebuffers() #0 !dbg !11 {
  ret void, !dbg !12
}

attributes #0 = { "safebuffers" }

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3}

!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "sb.c", directory: "")
!2 = !{i32 2, !"CodeView", i32 1}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !DISubroutineType(types: !{})
!7 = distinct !DISubprogram(name: "no_gs", scope: !1, file: !1, line: 1, type: !6, spFlags: DISPFlagDefinition, unit: !0)
!10 = !DILocation(line: 1, scope: !7)
!11 = distinct !DISubprogram(name: "with_safebuffers", scope: !1, file: !1, line: 2, type: !6, spFlags: DISPFlagDefinition, unit: !0)
!12 = !DILocation(line: 2, scope: !11)

; CHECK:      DisplayName: no_gs
; CHECK:      FrameProcSym {
; CHECK:        Flags [
; CHECK-NOT:      SafeBuffers
; CHECK:        ]
; CHECK:      DisplayName: with_safebuffers
; CHECK:      FrameProcSym {
; CHECK:        Flags [
; CHECK:          SafeBuffers (0x2000)
; CHECK:        ]
