; RUN: llvm-ml64 /nologo /c /W3 /WX /Cx /Fo %t1.obj %s
; RUN: llvm-ml64 /nologo /c /errorReport:none /Sl120 /Sp60 /SsSub /StTitle /Fo %t2.obj %s 2>&1 | FileCheck %s --check-prefix=WARN
; RUN: llvm-ml -m32 /nologo /c /Gz /Fo %t3.obj %s 2>&1 | FileCheck %s --check-prefix=GZ
; RUN: not llvm-ml64 /nologo /c /W3 /WX /DFOO=1 /DREDEF_TEST /Fo %t3.obj %s 2>&1 | FileCheck %s --check-prefix=REDEF-ERR
; RUN: llvm-ml64 /nologo /c /w /WX /DFOO=1 /DREDEF_TEST /Fo %t4.obj %s
; RUN: llvm-ml64 /nologo /c /W0 /WX /DFOO=1 /DREDEF_TEST /Fo %t5.obj %s
; RUN: not llvm-ml64 /nologo /c /W4 /Fo %t6.obj %s 2>&1 | FileCheck %s --check-prefix=BAD-W

IFDEF REDEF_TEST
FOO EQU 2
ENDIF

.code
Foo PROC
    ret
Foo ENDP
END

; WARN: ignoring unsupported 'errorReport:' option
; WARN: ignoring unsupported 'Sl' option
; WARN: ignoring unsupported 'Sp' option
; WARN: ignoring unsupported 'Ss' option
; WARN: ignoring unsupported 'St' option
; GZ: ignoring unsupported 'Gz' option
; REDEF-ERR: error: redefining 'FOO', already defined on the command line
; BAD-W: invalid warning level '4' for /W (expected 0-3)
