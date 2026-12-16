; RUN: llvm-ml64 /c /Zp1 /Fo %t_zp1.obj %s
; RUN: llvm-readobj --sections --section-data %t_zp1.obj | FileCheck %s --check-prefix=ZP1
; RUN: llvm-ml64 /c /Zp4 /Fo %t_zp4.obj %s
; RUN: llvm-readobj --sections --section-data %t_zp4.obj | FileCheck %s --check-prefix=ZP4
; RUN: llvm-ml64 /c /Zp8 /Fo %t_zp8.obj %s
; RUN: llvm-readobj --sections --section-data %t_zp8.obj | FileCheck %s --check-prefix=ZP8
; RUN: llvm-ml -m32 /c /Cu /Gd /Fo %t_cu_gd.obj %s
; RUN: llvm-readobj --symbols %t_cu_gd.obj | FileCheck %s --check-prefix=CUGD
; RUN: llvm-ml -m32 /c /Gz /Fo %t_gz.obj %s
; RUN: llvm-readobj --symbols %t_gz.obj | FileCheck %s --check-prefix=GZ

S STRUCT
  a BYTE ?
  b QWORD ?
S ENDS

.data
sz DD SIZEOF S, S.b

.code
MyFunc PROC, x:DWORD
  ret
MyFunc ENDP
END

; ZP1: Name: .data
; ZP1: 0000: 09000000 01000000

; ZP4: Name: .data
; ZP4: 0000: 0C000000 04000000

; ZP8: Name: .data
; ZP8: 0000: 10000000 08000000

; CUGD: Name: _MYFUNC
; GZ: Name: _MyFunc@4
