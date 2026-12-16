; RUN: llvm-ml -m32 /Fo %t.obj %s
; RUN: llvm-readobj --sections --section-data --symbols %t.obj | FileCheck %s

.386
.model flat

S1 CATSTR <hello>, <_>, <world>
L1 SIZESTR S1
P1 INSTR S1, <world>
P2 INSTR 4, S1, <l>
S2 SUBSTR S1, 7, 5

L2 EQU @SizeStr(<abcdef>)
P3 EQU @InStr(1, <abcdef>, <cd>)
P4 EQU @InStr(, <abcdef>, <ef>)
S3 TEXTEQU @SubStr(<abcdef>, 2, 3)

MakeLabel MACRO suffix, LabelType
%@CatStr(<label>, <suffix>) MACRO name
name LABEL LabelType
ENDM
ENDM

MakeLabel D, dword

.data
vals DD L1, P1, P2, L2, P3, P4
labelD MyDwordLbl
DD 12345678h

S1 DD 1
S2 DD 2
S3 DD 3

END

; CHECK: Name: .data
; CHECK: SectionData (
; CHECK-NEXT: 0000: 0B000000 07000000 04000000 06000000
; CHECK-NEXT: 0010: 03000000 05000000 78563412 01000000
; CHECK-NEXT: 0020: 02000000 03000000
; CHECK: Name: MyDwordLbl
; CHECK: Name: hello_world
; CHECK: Name: world
; CHECK: Name: bcd
