; RUN: llvm-ml64 -filetype=s %s /Fo - | FileCheck %s --check-prefix=ASM
; RUN: llvm-ml64 -filetype=obj %s /Fo %t.obj
; RUN: llvm-readobj --relocations %t.obj | FileCheck %s --check-prefix=RELOC

MyRec RECORD r_hi:3, r_mid:5, r_lo:8

S STRUCT
  a BYTE ?
  b DWORD 3 DUP (?)
S ENDS

P4 STRUCT 4
  a BYTE ?
  b DWORD ?
P4 ENDS

.data
arr WORD 5 DUP (0)
inst S <>
target DQ 0

; ASM-LABEL: v_sizeof_type:
; ASM-NEXT: .long 4
v_sizeof_type   dd SIZEOF DWORD

; ASM-LABEL: v_sizeof_struct:
; ASM-NEXT: .long 13
v_sizeof_struct dd SIZEOF S

; ASM-LABEL: v_sizeof_paren:
; ASM-NEXT: .long 13
v_sizeof_paren  dd SIZEOF(S)

; ASM-LABEL: v_sizeof_field:
; ASM-NEXT: .long 12
v_sizeof_field  dd SIZEOF S.b

; ASM-LABEL: v_sizeof_var:
; ASM-NEXT: .long 10
v_sizeof_var    dd SIZEOF arr

; ASM-LABEL: v_sizeof_inst:
; ASM-NEXT: .long 13
v_sizeof_inst   dd SIZEOF inst

; ASM-LABEL: v_sizeof_inst_f:
; ASM-NEXT: .long 12
v_sizeof_inst_f dd SIZEOF inst.b

; ASM-LABEL: v_size_var:
; ASM-NEXT: .long 10
v_size_var      dd SIZE arr

; ASM-LABEL: v_len_var:
; ASM-NEXT: .long 5
v_len_var       dd LENGTHOF arr

; ASM-LABEL: v_length_var:
; ASM-NEXT: .long 5
v_length_var    dd LENGTH arr

; ASM-LABEL: v_len_field:
; ASM-NEXT: .long 3
v_len_field     dd LENGTHOF S.b

; ASM-LABEL: v_type_var:
; ASM-NEXT: .long 2
v_type_var      dd TYPE arr

; ASM-LABEL: v_type_struct:
; ASM-NEXT: .long 13
v_type_struct   dd TYPE S

; ASM-LABEL: v_type_field:
; ASM-NEXT: .long 4
v_type_field    dd TYPE S.b

; ASM-LABEL: v_type_prim:
; ASM-NEXT: .long 8
v_type_prim     dd TYPE QWORD

; ASM-LABEL: v_width_rec:
; ASM-NEXT: .long 16
v_width_rec     dd WIDTH MyRec

; ASM-LABEL: v_width_fld:
; ASM-NEXT: .long 5
v_width_fld     dd WIDTH r_mid

; ASM-LABEL: v_low:
; ASM-NEXT: .long 120
v_low           dd LOW 12345678h

; ASM-LABEL: v_high:
; ASM-NEXT: .long 86
v_high          dd HIGH 12345678h

; ASM-LABEL: v_lowword:
; ASM-NEXT: .long 22136
v_lowword       dd LOWWORD 12345678h

; ASM-LABEL: v_highword:
; ASM-NEXT: .long 4660
v_highword      dd HIGHWORD 12345678h

; ASM-LABEL: v_low32:
; ASM-NEXT: .long 1432778632
v_low32         dd LOW32 1122334455667788h

; ASM-LABEL: v_high32:
; ASM-NEXT: .long 287454020
v_high32        dd HIGH32 1122334455667788h

; ASM-LABEL: v_p4:
; ASM-NEXT: .long 8
; ASM-NEXT: .long 4
v_p4            dd SIZEOF P4, P4.b

; ASM-LABEL: v_secrel:
; ASM-NEXT: .long target@SECREL32
v_secrel        dd SECTIONREL target

; ASM-LABEL: v_offset:
; ASM-NEXT: .quad target
v_offset        dq OFFSET target

; RELOC: IMAGE_REL_AMD64_SECREL target
; RELOC: IMAGE_REL_AMD64_ADDR64 target
END
