; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=x86_64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --codeview - | FileCheck %s --check-prefix=OBJ

; Verify CodeView FileChecksum emission and dumping for SHA384 (0x4, 48B) and
; SHA512 (0x5, 64B).

; ASM-DAG: .cv_file 1 "C:\\src\\a.c" "38B060A751AC96384CD9327EB1B1E36A21FDB71114BE07434C0CC7BF63F6E1DA274EDEBFE76F65FBD51AD2F14898B95B" 4
; ASM-DAG: .cv_file 2 "C:\\src\\b.c" "CF83E1357EEFB8BDF1542850D66D8007D620E4050B5715DC83F4A921D36CE9CE47D0D13C5D85F2B0FF8318D2877EEC2F63B931BD47417A81A538327AF927DA3E" 5

; OBJ:      SubSectionType: FileChecksums (0xF4)
; OBJ:      FileChecksum {
; OBJ-NEXT:   Filename: C:\src\a.c
; OBJ-NEXT:   ChecksumSize: 0x30
; OBJ-NEXT:   ChecksumKind: SHA384 (0x4)
; OBJ-NEXT:   ChecksumBytes (
; OBJ-NEXT:     0000: 38B060A7 51AC9638 4CD9327E B1B1E36A
; OBJ-NEXT:     0010: 21FDB711 14BE0743 4C0CC7BF 63F6E1DA
; OBJ-NEXT:     0020: 274EDEBF E76F65FB D51AD2F1 4898B95B
; OBJ-NEXT:   )
; OBJ-NEXT: }
; OBJ:      FileChecksum {
; OBJ-NEXT:   Filename: C:\src\b.c
; OBJ-NEXT:   ChecksumSize: 0x40
; OBJ-NEXT:   ChecksumKind: SHA512 (0x5)
; OBJ-NEXT:   ChecksumBytes (
; OBJ-NEXT:     0000: CF83E135 7EEFB8BD F1542850 D66D8007
; OBJ-NEXT:     0010: D620E405 0B5715DC 83F4A921 D36CE9CE
; OBJ-NEXT:     0020: 47D0D13C 5D85F2B0 FF8318D2 877EEC2F
; OBJ-NEXT:     0030: 63B931BD 47417A81 A538327A F927DA3E
; OBJ-NEXT:   )
; OBJ-NEXT: }

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

define void @f() !dbg !6 {
entry:
  ret void, !dbg !9
}

define void @g() !dbg !10 {
entry:
  ret void, !dbg !12
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "a.c", directory: "C:\\src", checksumkind: CSK_SHA384, checksum: "38b060a751ac96384cd9327eb1b1e36a21fdb71114be07434c0cc7bf63f6e1da274edebfe76f65fbd51ad2f14898b95b")
!2 = !DIFile(filename: "b.c", directory: "C:\\src", checksumkind: CSK_SHA512, checksum: "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e")
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !DISubroutineType(types: !{null})
!6 = distinct !DISubprogram(name: "f", scope: !1, file: !1, line: 1, type: !5, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0)
!9 = !DILocation(line: 1, column: 1, scope: !6)
!10 = distinct !DISubprogram(name: "g", scope: !2, file: !2, line: 2, type: !5, scopeLine: 2, spFlags: DISPFlagDefinition, unit: !0)
!12 = !DILocation(line: 2, column: 1, scope: !10)
