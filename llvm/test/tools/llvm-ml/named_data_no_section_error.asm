; RUN: split-file %s %t
; RUN: not llvm-ml -filetype=s %t/int.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=INT
; RUN: not llvm-ml -filetype=s %t/real.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=REAL
; RUN: not llvm-ml -filetype=s %t/named_struct.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=NSTRUCT
; RUN: not llvm-ml -filetype=s %t/anon_struct.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=ASTRUCT

;--- int.asm
; INT: error: expected section directive before assembly directive in 'DD' directive
x DD 1
END

;--- real.asm
; REAL: error: expected section directive before assembly directive in 'REAL4' directive
r REAL4 1.0
END

;--- named_struct.asm
S STRUCT
  a DD ?
S ENDS
; NSTRUCT: error: expected section directive before assembly directive in 'S' directive
v S <1>
END

;--- anon_struct.asm
S STRUCT
  a DD ?
S ENDS
; ASTRUCT: error: expected section directive before assembly directive
S <1>
END
