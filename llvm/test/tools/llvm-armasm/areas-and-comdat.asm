; RUN: llvm-armasm64 -nologo %s -o %t.obj
; RUN: llvm-readobj --sections --symbols %t.obj | FileCheck %s
; RUN: not llvm-armasm64 -nologo -filetype=null %s --defsym 2>&1 || true

; CHECK:      Name: .text
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_16BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_CODE
; CHECK-NEXT:   IMAGE_SCN_MEM_EXECUTE
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT: ]

; CHECK:      Name: .data
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_8BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT:   IMAGE_SCN_MEM_WRITE
; CHECK-NEXT: ]

; CHECK:      Name: .bss
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_4BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_UNINITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT:   IMAGE_SCN_MEM_WRITE
; CHECK-NEXT: ]

; CHECK:      Name: .rdata
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_8BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT: ]

; CHECK:      Name: .pdata
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_8BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT: ]

; CHECK:      Name: .text
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_16BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_CODE
; CHECK-NEXT:   IMAGE_SCN_LNK_COMDAT
; CHECK-NEXT:   IMAGE_SCN_MEM_EXECUTE
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT: ]

; CHECK:      Name: .pdata
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_4BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_LNK_COMDAT
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT: ]

; CHECK:      Name: .text
; CHECK:      Selection: NoDuplicates (0x1)
; CHECK:      Name: .pdata
; CHECK:      Selection: Associative (0x5)

    AREA |.text|, CODE, READONLY, ALIGN=4
    nop
    AREA |.data|, DATA, READWRITE, ALIGN=3
    DCD 1
    AREA |.bss|, DATA, READWRITE, NOINIT, ALIGN=2
    SPACE 8
    AREA |.rdata|, DATA, READONLY
    DCB "hi", 0
    AREA |.pdata|, PDATA
    DCD 0
    AREA |.text|{|myfn|}, CODE, READONLY, ALIGN=4
    EXPORT myfn
myfn PROC
    ret
    ENDP
    AREA |.pdata|{|myfn_p|}, READONLY, ALIGN=2, ASSOC=|.text|{|myfn|}
myfn_p
    DCD 0
    END
