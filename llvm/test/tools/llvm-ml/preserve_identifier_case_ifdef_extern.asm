; RUN: rm -rf %t && split-file %s %t
; RUN: llvm-ml64 -filetype=s -output-att-asm %t/ifdef_extern.asm /Fo - | FileCheck %s --check-prefix=NOCP
; RUN: llvm-ml64 /Cp -filetype=s -output-att-asm %t/ifdef_extern.asm /Fo - | FileCheck %s --check-prefix=CP
; RUN: not llvm-ml64 /Cp -filetype=s %t/err_proc.asm /Fo - 2>&1 | FileCheck %s --check-prefix=ERR-PROC
; RUN: not llvm-ml64 /Cp -filetype=s %t/err_seg.asm /Fo - 2>&1 | FileCheck %s --check-prefix=ERR-SEG
; RUN: llvm-ml64 -filetype=s %t/err_proc.asm /Fo /dev/null
; RUN: llvm-ml64 -filetype=s %t/err_seg.asm /Fo /dev/null

; NOCP-LABEL: MyFunc:
; NOCP:       movl $1, %eax
; NOCP:       movl $1, %ebx
; NOCP:       movl $1, %ecx
; NOCP:       retq

; CP-LABEL: MyFunc:
; CP:       movl $1, %eax
; CP:       movl $2, %ebx
; CP:       movl $1, %ecx
; CP:       retq

; ERR-PROC: error: endp does not match current procedure 'MyProc'
; ERR-SEG:  error: mismatched SEGMENT and ENDS directives

;--- ifdef_extern.asm
EXTERN my_ext:PROC

.code
MyFunc PROC
  IFDEF my_ext
    mov eax, 1
  ELSE
    mov eax, 2
  ENDIF

  IFDEF MY_EXT
    mov ebx, 1
  ELSE
    mov ebx, 2
  ENDIF

  IF 0
  ELSEIFDEF my_ext
    mov ecx, 1
  ELSE
    mov ecx, 2
  ENDIF

  .ERRNDEF my_ext, my_ext must be defined
  ret
MyFunc ENDP
END

;--- err_proc.asm
.code
MyProc PROC
  ret
myproc ENDP
END

;--- err_seg.asm
MySeg SEGMENT 'CODE'
  nop
myseg ENDS
END
