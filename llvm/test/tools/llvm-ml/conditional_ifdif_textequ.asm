; RUN: llvm-ml64 -filetype=s %s /Fo - | FileCheck %s

CURSEC TEXTEQU <_TEXT>
EMPTYSEC TEXTEQU <>

.data

; First operand is a TEXTEQU, second is a literal.
; CHECK-LABEL: t1:
; CHECK-NEXT: .long 1
t1:
IFIDN CURSEC, <_TEXT>
  dd 1
ELSE
  dd 0
ENDIF

; First operand is a literal, second is a TEXTEQU (as in macamd64.inc NESTED_ENTRY).
; CHECK-LABEL: t2:
; CHECK-NEXT: .long 2
t2:
IFDIF <_DATA>, CURSEC
  dd 2
ELSE
  dd 0
ENDIF

; Both operands are TEXTEQUs, case-insensitive.
; CHECK-LABEL: t3:
; CHECK-NEXT: .long 3
OTHER TEXTEQU <_text>
t3:
IFIDNI CURSEC, OTHER
  dd 3
ELSE
  dd 0
ENDIF

; Built-in text macro @CurSeg as first operand.
; CHECK-LABEL: t4:
; CHECK-NEXT: .long 4
t4:
IFIDNI @CurSeg, <.data>
  dd 4
ELSE
  dd 0
ENDIF

; IFB / IFNB with TEXTEQU.
; CHECK-LABEL: t5:
; CHECK-NEXT: .long 5
t5:
IFB EMPTYSEC
  IFNB CURSEC
    dd 5
  ENDIF
ENDIF

; Nested IFDIF inside inactive IF 0 must stay ignored (and not parse bad args).
; CHECK-LABEL: t6:
; CHECK-NEXT: .long 6
t6:
IF 0
  IFIDN <A>, <A>
    dd 999
  ENDIF
  IFDIF not_a_text_item, also_not_a_text_item
    dd 888
  ENDIF
ENDIF
  dd 6

; ELSEIFIDN / ELSEIFDIF with TEXTEQU on both sides.
; CHECK-LABEL: t7:
; CHECK-NEXT: .long 7
t7:
IFIDN CURSEC, <_DATA>
  dd 0
ELSEIFIDNI <_text>, CURSEC
  dd 7
ELSE
  dd 0
ENDIF

END
