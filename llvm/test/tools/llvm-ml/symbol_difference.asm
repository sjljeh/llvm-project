; RUN: llvm-ml -filetype=s -output-att-asm %s /Fo - | FileCheck %s --check-prefix=CHECK32
; RUN: llvm-ml64 -filetype=s -output-att-asm %s /Fo - | FileCheck %s --check-prefix=CHECK64
; RUN: llvm-ml64 /c %s /Fo %t.obj
; RUN: llvm-objdump -dr --x86-asm-syntax=intel %t.obj | FileCheck %s --check-prefix=OBJ64
; RUN: not llvm-ml -filetype=s -DERR %s /Fo - 2>&1 | FileCheck %s --check-prefix=ERR
; RUN: not llvm-ml64 /c -DCROSS_SEC %s /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=CROSS
; RUN: not llvm-ml64 /c -DCROSS_FWD %s /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=CROSS
; RUN: not llvm-ml64 /c -DCROSS_DATA %s /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=CROSS
; RUN: not llvm-ml64 /c -DUNDEF_SYM %s /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=UNDEF

.data
var_a DQ 1111h
var_b DQ 2222h

.code

base:
mov eax, target - base
mov ecx, offset target - base
mov edx, offset target - offset base
mov ebx, target - base + 4
mov eax, dword ptr [eax + target - base]
mov dword ptr [target - base], eax
mov eax, (target - base)
mov eax, (target - base) + 4
mov eax, [var_b - var_a]
mov eax, dword ptr [var_b - var_a]
target:

ifdef ERR
mov eax, target - base * 2
mov eax, (target - base) * 2
endif

ifdef CROSS_SEC
mov eax, var_a - base
endif

ifdef CROSS_FWD
mov eax, later_data - base
.data
later_data DQ 3333h
.code
endif

ifdef CROSS_DATA
.data
DD var_a - base
.code
endif

ifdef UNDEF_SYM
mov eax, nosuch - base
endif

; CHECK32: movl $target-base, %eax
; CHECK32: movl $target-base, %ecx
; CHECK32: movl $target-base, %edx
; CHECK32: movl $target-base+4, %ebx
; CHECK32: movl target-base(%eax), %eax
; CHECK32: movl %eax, target-base
; CHECK32: movl $target-base, %eax
; CHECK32: movl $target-base+4, %eax
; CHECK32: movl var_b-var_a, %eax
; CHECK32: movl var_b-var_a, %eax

; CHECK64: movl $target-base, %eax
; CHECK64: movl $target-base, %ecx
; CHECK64: movl $target-base, %edx
; CHECK64: movl $target-base+4, %ebx
; CHECK64: movl target-base(%eax), %eax
; CHECK64: movl %eax, target-base
; CHECK64: movl $target-base, %eax
; CHECK64: movl $target-base+4, %eax
; CHECK64: movl var_b-var_a, %eax
; CHECK64: movl var_b-var_a, %eax

; OBJ64: mov eax, dword ptr [0x8]
; OBJ64: mov eax, dword ptr [0x8]
; OBJ64-NOT: IMAGE_REL

; ERR: error:
; ERR: error:

; CROSS: error: operands must be in same segment
; UNDEF: error: undefined symbol 'nosuch'

END
