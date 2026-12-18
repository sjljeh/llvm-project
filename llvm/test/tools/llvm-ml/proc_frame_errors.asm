; RUN: rm -rf %t && split-file %s %t
; RUN: not llvm-ml64 /nologo /c /Fo%t/missing.obj %t/missing_endprolog.asm 2>&1 | FileCheck %s --check-prefix=ERR-ENDPROLOG
; RUN: not llvm-ml64 /nologo /c /Fo%t/uses.obj %t/frame_uses.asm 2>&1 | FileCheck %s --check-prefix=ERR-USES
; RUN: llvm-ml64 /nologo /c /Fo%t/valid.obj %t/valid_frame_params.asm
; RUN: llvm-readobj --unwind %t/valid.obj | FileCheck %s --check-prefix=VALID

; ERR-ENDPROLOG: error: Missing .ENDPROLOG
; ERR-USES: error: USES is not allowed in a PROC FRAME procedure
; VALID: StartAddress: ok_frame
; VALID: PrologSize: 4

;--- missing_endprolog.asm
.code
f PROC FRAME
  push rbx
  .pushreg rbx
  pop rbx
  ret
f ENDP
END

;--- frame_uses.asm
.code
f_uses PROC FRAME USES rbx rsi, a:QWORD
  .endprolog
  mov rax, a
  ret
f_uses ENDP
END

;--- valid_frame_params.asm
.code
ok_frame PROC FRAME, a:QWORD
  push rbp
  .pushreg rbp
  mov rbp, rsp
  .setframe rbp, 0
  .endprolog
  mov rax, a
  pop rbp
  ret
ok_frame ENDP
END
