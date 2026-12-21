; RUN: split-file %s %t
; RUN: llc -mtriple=i686-pc-windows-msvc < %t/x86.ll | FileCheck %s --check-prefix=X86
; RUN: llc -mtriple=i686-pc-windows-msvc -filetype=obj < %t/x86.ll -o %t32.obj
; RUN: llvm-objdump -r %t32.obj | FileCheck %s --check-prefix=X86-RELOC
; RUN: llc -mtriple=x86_64-pc-windows-msvc < %t/x64.ll | FileCheck %s --check-prefix=X64

; Verify S_FRAMEPROC emits the exception handler address (SECREL32 + SECTION)
; on 32-bit x86 frame-based EH (L__ehtable$ for SEH, ___ehhandler$ for C++ EH)
; and leaves it 0:0 on table-based Win64 unwind targets and non-EH functions.

; X86-LABEL: # Symbol subsection for seh_func
; X86:       .short  4114                            # Record kind: S_FRAMEPROC
; X86:       .secrel32       L__ehtable$seh_func     # Exception handler offset
; X86-NEXT:  .secidx L__ehtable$seh_func             # Exception handler section

; X86-LABEL: # Symbol subsection for cxx_eh_func
; X86:       .short  4114                            # Record kind: S_FRAMEPROC
; X86:       .secrel32       ___ehhandler$cxx_eh_func # Exception handler offset
; X86-NEXT:  .secidx ___ehhandler$cxx_eh_func        # Exception handler section

; X86-LABEL: # Symbol subsection for plain_func
; X86:       .short  4114                            # Record kind: S_FRAMEPROC
; X86:       .long   0                               # Exception handler offset
; X86-NEXT:  .short  0                               # Exception handler section

; X86-RELOC-LABEL: RELOCATION RECORDS FOR [.debug$S]:
; X86-RELOC:       IMAGE_REL_I386_SECREL    .xdata
; X86-RELOC-NEXT:  IMAGE_REL_I386_SECTION   .xdata
; X86-RELOC:       IMAGE_REL_I386_SECREL    ___ehhandler$cxx_eh_func
; X86-RELOC-NEXT:  IMAGE_REL_I386_SECTION   ___ehhandler$cxx_eh_func

; X64-LABEL: # Symbol subsection for x64_seh_func
; X64:       .short  4114                            # Record kind: S_FRAMEPROC
; X64:       .long   0                               # Exception handler offset
; X64-NEXT:  .short  0                               # Exception handler section

;--- x86.ll
declare void @may_throw()
declare i32 @_except_handler3(...)
declare i32 @__CxxFrameHandler3(...)

define void @seh_func() personality ptr @_except_handler3 !dbg !10 {
entry:
  invoke void @may_throw()
      to label %done unwind label %catch.dispatch, !dbg !13

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller, !dbg !13

catch:
  %cp = catchpad within %cs [ptr @seh_filter], !dbg !13
  catchret from %cp to label %done, !dbg !13

done:
  ret void, !dbg !14
}

define internal i32 @seh_filter() {
entry:
  ret i32 1
}

define void @cxx_eh_func() personality ptr @__CxxFrameHandler3 !dbg !15 {
entry:
  invoke void @may_throw()
      to label %done unwind label %catch.dispatch, !dbg !16

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller, !dbg !16

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null], !dbg !16
  catchret from %cp to label %done, !dbg !16

done:
  ret void, !dbg !17
}

define void @plain_func() !dbg !21 {
entry:
  ret void, !dbg !22
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug, enums: !2)
!1 = !DIFile(filename: "t.cpp", directory: "C:\\src")
!2 = !{}
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!10 = distinct !DISubprogram(name: "seh_func", scope: !1, file: !1, line: 1, type: !11, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!11 = !DISubroutineType(types: !12)
!12 = !{null}
!13 = !DILocation(line: 2, scope: !10)
!14 = !DILocation(line: 3, scope: !10)
!15 = distinct !DISubprogram(name: "cxx_eh_func", scope: !1, file: !1, line: 5, type: !11, scopeLine: 5, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!16 = !DILocation(line: 6, scope: !15)
!17 = !DILocation(line: 7, scope: !15)
!21 = distinct !DISubprogram(name: "plain_func", scope: !1, file: !1, line: 13, type: !11, scopeLine: 13, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!22 = !DILocation(line: 14, scope: !21)

;--- x64.ll
declare void @may_throw()
declare i32 @__C_specific_handler(...)

define void @x64_seh_func() personality ptr @__C_specific_handler !dbg !18 {
entry:
  invoke void @may_throw()
      to label %done unwind label %catch.dispatch, !dbg !19

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller, !dbg !19

catch:
  %cp = catchpad within %cs [ptr @seh_filter], !dbg !19
  catchret from %cp to label %done, !dbg !19

done:
  ret void, !dbg !20
}

define internal i32 @seh_filter() {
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
!11 = !DISubroutineType(types: !12)
!12 = !{null}
!18 = distinct !DISubprogram(name: "x64_seh_func", scope: !1, file: !1, line: 9, type: !11, scopeLine: 9, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !2)
!19 = !DILocation(line: 10, scope: !18)
!20 = !DILocation(line: 11, scope: !18)
