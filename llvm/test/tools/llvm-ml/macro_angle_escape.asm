; RUN: split-file %s %t
; RUN: llvm-ml -filetype=s %t/valid.asm /Fo - | FileCheck %s --check-prefix=VALID
; RUN: not llvm-ml -filetype=s %t/unclosed_bang.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=ERR

;--- valid.asm
Emit MACRO txt
    db "(&txt)", 0
ENDM

.data
; VALID-LABEL: s1:
; VALID-NEXT: .byte 40
; VALID-NEXT: .byte 97
; VALID-NEXT: .byte 62
; VALID-NEXT: .byte 98
; VALID-NEXT: .byte 41
; VALID-NEXT: .byte 0
s1:
    Emit <a!>b>
; VALID-LABEL: s2:
; VALID-NEXT: .byte 40
; VALID-NEXT: .byte 97
; VALID-NEXT: .byte 33
; VALID-NEXT: .byte 98
; VALID-NEXT: .byte 41
; VALID-NEXT: .byte 0
s2:
    Emit <a!!b>
; VALID-LABEL: s3:
; VALID-NEXT: .byte 40
; VALID-NEXT: .byte 97
; VALID-NEXT: .byte 60
; VALID-NEXT: .byte 98
; VALID-NEXT: .byte 62
; VALID-NEXT: .byte 99
; VALID-NEXT: .byte 41
; VALID-NEXT: .byte 0
s3:
    Emit <a!<b!>c>
; VALID-LABEL: s4:
; VALID-NEXT: .byte 40
; VALID-NEXT: .byte 41
; VALID-NEXT: .byte 0
s4:
    Emit <>
; VALID-LABEL: s5:
; VALID-NEXT: .byte 40
; VALID-NEXT: .byte 60
; VALID-NEXT: .byte 102
; VALID-NEXT: .byte 111
; VALID-NEXT: .byte 111
; VALID-NEXT: .byte 62
; VALID-NEXT: .byte 41
; VALID-NEXT: .byte 0
s5:
    Emit <<foo>>
END

;--- unclosed_bang.asm
; Ensure trailing '!' at EOF inside unclosed angle-bracket text does not
; read past the end of the buffer.
; ERR: error:
T TEXTEQU <foo!
