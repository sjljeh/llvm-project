; RUN: not llvm-ml -m32 /safeseh /c /Fo /dev/null %s 2>&1 | FileCheck %s --implicit-check-not=error:
; RUN: llvm-ml -m32 /safeseh /DVALID_ONLY /c /Fo %t.ok.obj %s

; .SAFESEH must reject non-PROC symbols, data variables, EQU absolutes,
; non-PROC externs, undefined symbols, and PROCs in non-executable segments
; (matching MSVC ml.exe error A2216), while accepting PROCs in executable
; segments, PROTOs, and EXTERN ...:PROC / :NEAR.

.model flat, C

EXTERN ExtHandler:PROC
EXTERN ExtNear:NEAR
MyProto PROTO

.code
GoodHandler PROC
    xor eax, eax
    ret
GoodHandler ENDP

.SAFESEH GoodHandler
.SAFESEH ExtHandler
.SAFESEH ExtNear
.SAFESEH MyProto

IFNDEF VALID_ONLY
EXTERN _imp__ExitProcess@4:DWORD

.data
my_data_var DWORD 1234h

DataProc PROC
    ret
DataProc ENDP

.code
my_abs EQU 1234h
my_label:
    ret

; CHECK: :[[# @LINE + 1]]:10: error: .SAFESEH argument must be a PROC in an executable segment: my_data_var
.SAFESEH my_data_var
; CHECK: :[[# @LINE + 1]]:10: error: .SAFESEH argument must be a PROC in an executable segment: DataProc
.SAFESEH DataProc
; CHECK: :[[# @LINE + 1]]:10: error: .SAFESEH argument must be a PROC in an executable segment: my_abs
.SAFESEH my_abs
; CHECK: :[[# @LINE + 1]]:10: error: .SAFESEH argument must be a PROC in an executable segment: _imp__ExitProcess@4
.SAFESEH _imp__ExitProcess@4
; CHECK: :[[# @LINE + 1]]:10: error: .SAFESEH argument must be a PROC in an executable segment: my_label
.SAFESEH my_label
; CHECK: :[[# @LINE + 1]]:10: error: .SAFESEH argument must be a PROC in an executable segment: NoSuchSym
.SAFESEH NoSuchSym
ENDIF

END
