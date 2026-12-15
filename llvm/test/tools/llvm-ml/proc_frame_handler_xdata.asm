; RUN: llvm-ml64 /c /Fo %t.obj %s
; RUN: llvm-readobj --sections --section-data --unwind %t.obj | FileCheck %s

; PROC FRAME:<handler> must append a 4-byte zero HandlerData word after the
; exception handler RVA in .xdata (matching ml64.exe), so subsequent functions'
; UNWIND_INFO headers are never aliased as HandlerData.

EXTERN my_handler:PROC

.code

; Zero unwind codes: 4B header + 4B handler RVA + 4B zero HandlerData = 12B (0x0C).
f_zero PROC FRAME:my_handler
    .endprolog
    ret
f_zero ENDP

; Odd unwind code count (1): 4B header + 2B code + 2B pad + 4B handler RVA + 4B zero HandlerData = 16B (0x10).
f_odd PROC FRAME:my_handler
    sub rsp, 40
    .allocstack 40
    .endprolog
    add rsp, 40
    ret
f_odd ENDP

; Even unwind code count (2): 4B header + 4B codes + 4B handler RVA + 4B zero HandlerData = 16B (0x10).
f_even PROC FRAME:my_handler
    push rbx
    .pushreg rbx
    sub rsp, 32
    .allocstack 32
    .endprolog
    add rsp, 32
    pop rbx
    ret
f_even ENDP

; Plain PROC FRAME immediately following must start at .xdata + 0x2C (12 + 16 + 16 = 44).
f_plain PROC FRAME
    sub rsp, 40
    .allocstack 40
    .endprolog
    add rsp, 40
    ret
f_plain ENDP

END

; CHECK:      Name: .xdata
; CHECK:      RawDataSize: 0x34
; CHECK:      SectionData (
; CHECK-NEXT:   0000: 19000000 00000000 00000000 19040100
; CHECK-NEXT:   0010: 04420000 00000000 00000000 19050200
; CHECK-NEXT:   0020: 05320130 00000000 00000000 01040100
; CHECK-NEXT:   0030: 04420000
; CHECK-NEXT: )
; CHECK:      StartAddress: f_zero
; CHECK:      UnwindInfoAddress: .xdata (
; CHECK:      StartAddress: f_odd
; CHECK:      UnwindInfoAddress: .xdata +0xC
; CHECK:      StartAddress: f_even
; CHECK:      UnwindInfoAddress: .xdata +0x1C
; CHECK:      StartAddress: f_plain
; CHECK:      UnwindInfoAddress: .xdata +0x2C
