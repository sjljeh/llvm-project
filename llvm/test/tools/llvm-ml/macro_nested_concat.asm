; RUN: split-file %s %t
; RUN: llvm-ml -filetype=s %t/nested.asm /Fo - | FileCheck %s --check-prefix=NESTED
; RUN: not llvm-ml -filetype=s %t/unclosed_in_macro.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=ERR

;--- nested.asm
MakeGlobal macro suffix, DataType
global&suffix macro name, val
name &DataType val
endm
endm

MakePct macro pref, suf
MName TEXTEQU <pref&suf>
%MName macro name, val
name dd val
endm
endm

MakeGlobal D, dd
MakeGlobal W, dw
MakePct emit_, val

.data
; NESTED-LABEL: g1:
; NESTED-NEXT: .long 123
globalD g1, 123
; NESTED-LABEL: g2:
; NESTED-NEXT: .short 45
globalW g2, 45
; NESTED-LABEL: g3:
; NESTED-NEXT: .long 678
emit_val g3, 678
END

;--- unclosed_in_macro.asm
; Ensure malformed nested macro inside macro expansion diagnoses cleanly
; instead of asserting on EndStatementAtEOFStack.
BadMacro macro
inner macro
  nop
endm
; ERR: error: no matching 'endm' in definition
BadMacro
END
