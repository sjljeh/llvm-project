; RUN: llvm-ml -m32 -filetype=obj %s /Fo %t.obj
; RUN: llvm-objdump -d -r --section=_TEXT16 --triple=i386-unknown-code16 %t.obj | FileCheck %s --check-prefix=CHECK16
; RUN: llvm-objdump -d -r --section=_TEXT32 %t.obj | FileCheck %s --check-prefix=CHECK32

.686p

_TEXT16 SEGMENT USE16 PUBLIC 'CODE'
ASSUME CS:_TEXT16, DS:_TEXT16

var_w dw 0
var_d dd 0
var_f df 0

PUBLIC test16
test16:
  call word ptr [bx]
  call word ptr [bp-4]
  call word ptr ds:[var_w]
  call [var_w]
  call dword ptr [bx]
  call dword ptr ss:[bp-16]
  call dword ptr ds:[var_d]
  call [var_d]
  call dword ptr es:[bx]
  call dword ptr [ebx]
  call fword ptr [bx]
  call fword ptr [bp-4]
  call [var_f]
  call ax
  call eax
  call test16

  jmp word ptr [bx]
  jmp word ptr [bp-4]
  jmp [var_w]
  jmp dword ptr [bx]
  jmp dword ptr ss:[bp-16]
  jmp dword ptr ds:[var_d]
  jmp [var_d]
  jmp dword ptr es:[bx]
  jmp dword ptr [ebx]
  jmp fword ptr [bx]
  jmp fword ptr [bp-4]
  jmp [var_f]
  jmp ax
  jmp eax
  jmp test16

; CHECK16-LABEL: <test16>:
; CHECK16-NEXT:  ff 17                   callw *(%bx)
; CHECK16-NEXT:  ff 56 fc                callw *-0x4(%bp)
; CHECK16-NEXT:  ff 16 00 00             callw *0x0
; CHECK16-NEXT:  IMAGE_REL_I386_DIR16 var_w
; CHECK16-NEXT:  ff 16 00 00             callw *0x0
; CHECK16-NEXT:  IMAGE_REL_I386_DIR16 var_w
; CHECK16-NEXT:  ff 1f                   lcallw *(%bx)
; CHECK16-NEXT:  ff 5e f0                lcallw *-0x10(%bp)
; CHECK16-NEXT:  ff 1e 00 00             lcallw *0x0
; CHECK16-NEXT:  IMAGE_REL_I386_DIR16 var_d
; CHECK16-NEXT:  ff 1e 00 00             lcallw *0x0
; CHECK16-NEXT:  IMAGE_REL_I386_DIR16 var_d
; CHECK16-NEXT:  26 ff 1f                lcallw *%es:(%bx)
; CHECK16-NEXT:  67 ff 1b                lcallw *(%ebx)
; CHECK16-NEXT:  66 ff 1f                lcalll *(%bx)
; CHECK16-NEXT:  66 ff 5e fc             lcalll *-0x4(%bp)
; CHECK16-NEXT:  66 ff 1e 00 00          lcalll *0x0
; CHECK16-NEXT:  IMAGE_REL_I386_DIR16 var_f
; CHECK16-NEXT:  ff d0                   callw *%ax
; CHECK16-NEXT:  66 ff d0                calll *%eax
; CHECK16-NEXT:  e8 {{.*}}               callw
; CHECK16-NEXT:  ff 27                   jmpw *(%bx)
; CHECK16-NEXT:  ff 66 fc                jmpw *-0x4(%bp)
; CHECK16-NEXT:  ff 26 00 00             jmpw *0x0
; CHECK16-NEXT:  IMAGE_REL_I386_DIR16 var_w
; CHECK16-NEXT:  ff 2f                   ljmpw *(%bx)
; CHECK16-NEXT:  ff 6e f0                ljmpw *-0x10(%bp)
; CHECK16-NEXT:  ff 2e 00 00             ljmpw *0x0
; CHECK16-NEXT:  IMAGE_REL_I386_DIR16 var_d
; CHECK16-NEXT:  ff 2e 00 00             ljmpw *0x0
; CHECK16-NEXT:  IMAGE_REL_I386_DIR16 var_d
; CHECK16-NEXT:  26 ff 2f                ljmpw *%es:(%bx)
; CHECK16-NEXT:  67 ff 2b                ljmpw *(%ebx)
; CHECK16-NEXT:  66 ff 2f                ljmpl *(%bx)
; CHECK16-NEXT:  66 ff 6e fc             ljmpl *-0x4(%bp)
; CHECK16-NEXT:  66 ff 2e 00 00          ljmpl *0x0
; CHECK16-NEXT:  IMAGE_REL_I386_DIR16 var_f
; CHECK16-NEXT:  ff e0                   jmpw *%ax
; CHECK16-NEXT:  66 ff e0                jmpl *%eax
; CHECK16-NEXT:  eb {{.*}}               jmp

_TEXT16 ENDS

_TEXT32 SEGMENT USE32 PUBLIC 'CODE'
ASSUME CS:_TEXT32, DS:_TEXT32

v32_w dw 0
v32_d dd 0
v32_arr dd 0, 0
v32_f df 0

PUBLIC test32
test32:
  call word ptr [ebx]
  call dword ptr [ebx]
  call fword ptr [ebx]
  call [v32_w]
  call [v32_d]
  call [v32_d + 4]
  call v32_arr
  call [v32_arr + 4]
  call [v32_f]
  jmp word ptr [ebx]
  jmp dword ptr [ebx]
  jmp fword ptr [ebx]
  jmp [v32_w]
  jmp [v32_d]
  jmp [v32_f]

; CHECK32-LABEL: <test32>:
; CHECK32-NEXT:  66 ff 13                callw *(%ebx)
; CHECK32-NEXT:  ff 13                   calll *(%ebx)
; CHECK32-NEXT:  ff 1b                   lcalll *(%ebx)
; CHECK32-NEXT:  66 ff 15 00 00 00 00    callw *0x0
; CHECK32-NEXT:  IMAGE_REL_I386_DIR32 v32_w
; CHECK32-NEXT:  ff 15 00 00 00 00       calll *0x0
; CHECK32-NEXT:  IMAGE_REL_I386_DIR32 v32_d
; CHECK32-NEXT:  ff 15 04 00 00 00       calll *0x4
; CHECK32-NEXT:  IMAGE_REL_I386_DIR32 v32_d
; CHECK32-NEXT:  ff 15 00 00 00 00       calll *0x0
; CHECK32-NEXT:  IMAGE_REL_I386_DIR32 v32_arr
; CHECK32-NEXT:  ff 15 04 00 00 00       calll *0x4
; CHECK32-NEXT:  IMAGE_REL_I386_DIR32 v32_arr
; CHECK32-NEXT:  ff 1d 00 00 00 00       lcalll *0x0
; CHECK32-NEXT:  IMAGE_REL_I386_DIR32 v32_f
; CHECK32-NEXT:  66 ff 23                jmpw *(%ebx)
; CHECK32-NEXT:  ff 23                   jmpl *(%ebx)
; CHECK32-NEXT:  ff 2b                   ljmpl *(%ebx)
; CHECK32-NEXT:  66 ff 25 00 00 00 00    jmpw *0x0
; CHECK32-NEXT:  IMAGE_REL_I386_DIR32 v32_w
; CHECK32-NEXT:  ff 25 00 00 00 00       jmpl *0x0
; CHECK32-NEXT:  IMAGE_REL_I386_DIR32 v32_d
; CHECK32-NEXT:  ff 2d 00 00 00 00       ljmpl *0x0
; CHECK32-NEXT:  IMAGE_REL_I386_DIR32 v32_f

_TEXT32 ENDS

END
