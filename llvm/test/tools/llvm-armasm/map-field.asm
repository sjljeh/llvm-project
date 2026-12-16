; RUN: llvm-armasm64 -nologo %s -o %t.obj
; RUN: llvm-readobj --sections --section-data %t.obj | FileCheck %s

; CHECK: Name: .data
; CHECK: SectionData (
; CHECK-NEXT: 0000: 10000000 14000000 20000000 24000000
; CHECK-NEXT: 0010: 13000000 00000000 08000000 08000000

    AREA |.data|, DATA, READWRITE, ALIGN=3
    MAP 0x10
fldA FIELD 4
fldB # 8
    # 4
fldC FIELD 4
    DCD fldA, fldB, fldC, {VAR}

    ^ 0, x19
rfld1 # 8
rfld2 # 4
    DCD :BASE: rfld2, :INDEX: rfld1, :INDEX: rfld2, rfld2 - rfld1
    END
