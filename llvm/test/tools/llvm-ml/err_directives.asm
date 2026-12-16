; RUN: split-file %s %t
; RUN: llvm-ml64 -filetype=s %t/nonfiring.asm /Fo - | FileCheck %s --check-prefix=OK
; RUN: not llvm-ml64 -filetype=s %t/fire_errdifi.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=FIRE1
; RUN: not llvm-ml64 -filetype=s %t/fire_erridni.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=FIRE2

;--- nonfiring.asm
; None of these should fire or corrupt TheCondState.Ignore.
.ERRIDN  <Foo>, <Bar>, should not fire
.ERRIDNI <Foo>, <Bar>, should not fire
.ERRDIF  <Foo>, <Foo>, should not fire
.ERRDIFI <Foo>, <foo>, should not fire
.ERRB    <nonblank>, should not fire
.ERRNB   <>, should not fire
.ERRE    1, should not fire
.ERRNZ   0, should not fire

IF 0
  .ERR should be ignored inside IF 0
  .ERRIDN <A>, <A>, should be ignored inside IF 0
ENDIF

.data
; OK-LABEL: after_err:
; OK-NEXT: .long 99
after_err DD 99
END

;--- fire_errdifi.asm
; FIRE1: error: mismatch case-insensitive
.ERRDIFI <Foo>, <Bar>, mismatch case-insensitive
END

;--- fire_erridni.asm
; FIRE2: error: equal case-insensitive
.ERRIDNI <Foo>, <foo>, equal case-insensitive
END
