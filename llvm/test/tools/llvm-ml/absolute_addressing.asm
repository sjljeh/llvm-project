; RUN: llvm-ml64 -filetype=obj %s /Fo %t.obj
; RUN: llvm-objdump -dr %t.obj | FileCheck %s

.code

t1:
mov al, byte ptr [06f6ch]
mov dword ptr [06f04h], eax
call qword ptr [gs:30h]
jmp qword ptr [06f6ch]

; CHECK-LABEL: <t1>:
; CHECK-NEXT: 0: 8a 04 25 6c 6f 00 00 movb 0x6f6c, %al
; CHECK-NEXT: 7: 89 04 25 04 6f 00 00 movl %eax, 0x6f04
; CHECK-NEXT: e: 65 ff 14 25 30 00 00 00 callq *%gs:0x30
; CHECK-NEXT: 16: ff 24 25 6c 6f 00 00 jmpq *0x6f6c

END
