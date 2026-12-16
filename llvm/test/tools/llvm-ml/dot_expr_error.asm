; RUN: split-file %s %t
; RUN: not llvm-ml -filetype=s %t/leading_dot.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=ERR1
; RUN: not llvm-ml -filetype=s %t/dot_type.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=ERR2
; RUN: llvm-ml -filetype=s %t/with_dotname.asm /Fo - | FileCheck %s --check-prefix=OK

;--- leading_dot.asm
.data
; ERR1: error: unexpected leading '.' in symbol '.foo'
dd .foo
END

;--- dot_type.asm
.data
; ERR2: error: unexpected leading '.' in symbol '.TYPE'
dd .TYPE rcx
END

;--- with_dotname.asm
OPTION DOTNAME
.S STRUCT
  a DD ?
  b DD ?
.S ENDS
.data
.foo DD 1
; OK-LABEL: x:
; OK-NEXT: .long .foo
x DD .foo
; OK-LABEL: y:
; OK-NEXT: .long 4
y DD .S.b
END
