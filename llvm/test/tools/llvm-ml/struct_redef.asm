; RUN: split-file %s %t
; RUN: llvm-ml64 -filetype=s %t/identical.asm /Fo - | FileCheck %s --check-prefix=OK
; RUN: not llvm-ml64 -filetype=s %t/mismatch.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=MISMATCH
; RUN: not llvm-ml64 -filetype=s %t/unclosed.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=UNCLOSED

;--- identical.asm
CsFrame STRUCT
    P1Home DQ ?
    P2Home DQ ?
CsFrame ENDS

CsFrame STRUCT
    P1Home DQ ?
    P2Home DQ ?
CsFrame ENDS

.data
; OK-LABEL: sz:
; OK-NEXT: .long 16
; OK-NEXT: .long 8
sz DD SIZEOF CsFrame, CsFrame.P2Home
; OK-LABEL: inst:
; OK-NEXT: .quad 1
; OK-NEXT: .quad 2
inst CsFrame <1, 2>
END

;--- mismatch.asm
BadS STRUCT
    a DWORD ?
BadS ENDS

BadS STRUCT
    a QWORD ?
; MISMATCH: error: redefinition of 'BadS' with different layout
BadS ENDS
END

;--- unclosed.asm
OpenS STRUCT
    a DWORD ?
; UNCLOSED: error: unclosed struct or union definition 'OpenS'
END
