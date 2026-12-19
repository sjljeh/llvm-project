; RUN: llc -mtriple=aarch64-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=arm64ec-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM64EC
; RUN: llc -mtriple=aarch64-pc-windows-msvc -filetype=obj -o %t.a64.obj %s
; RUN: llvm-readobj --unwind %t.a64.obj | FileCheck %s --check-prefix=UNWIND
; RUN: llc -mtriple=arm64ec-pc-windows-msvc -filetype=obj -o %t.ec.obj %s
; RUN: llvm-readobj --unwind %t.ec.obj | FileCheck %s --check-prefix=UNWIND-EC

; Functions with /GS (stack protector) or EH plus patchable-function-entry must
; not split WinCFI ranges via AArch64WinCFI (which omits .seh_proc around
; __GSHandlerCheck/.seh_handlerdata) and must emit matching .seh_nop opcodes
; for post-entry patchable NOPs inside the SEH prologue.

declare i32 @__C_specific_handler(...)
declare void @ext_use(ptr)
declare void @ext_throw()

define dso_local i32 @pfe_gs(i32 %x) sspstrong "patchable-function-entry"="2" {
entry:
  %buf = alloca [64 x i8], align 1
  call void @ext_use(ptr %buf)
  %idx = and i32 %x, 63
  %gep = getelementptr inbounds [64 x i8], ptr %buf, i32 0, i32 %idx
  %v = load i8, ptr %gep, align 1
  %r = sext i8 %v to i32
  ret i32 %r
}

define dso_local i32 @pfe_prefix_gs(i32 %x) sspstrong "patchable-function-entry"="0" "patchable-function-prefix"="2" {
entry:
  %buf = alloca [64 x i8], align 1
  call void @ext_use(ptr %buf)
  %idx = and i32 %x, 63
  %gep = getelementptr inbounds [64 x i8], ptr %buf, i32 0, i32 %idx
  %v = load i8, ptr %gep, align 1
  %r = sext i8 %v to i32
  ret i32 %r
}

define dso_local i32 @pfe_seh_gs(i32 %x) sspstrong "patchable-function-entry"="2" "patchable-function-prefix"="2" personality ptr @__C_specific_handler {
entry:
  %buf = alloca [64 x i8], align 1
  call void @ext_use(ptr %buf)
  invoke void @ext_throw()
          to label %done unwind label %dispatch
dispatch:
  %cs = catchswitch within none [label %handler] unwind to caller
handler:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %done
done:
  %v = load i8, ptr %buf, align 1
  %r = sext i8 %v to i32
  ret i32 %r
}

; ARM64-LABEL: pfe_gs:
; ARM64:       .seh_proc pfe_gs
; ARM64-NEXT:  .seh_handler __GSHandlerCheck, @unwind, @except
; ARM64:       nop
; ARM64-NEXT:  nop
; ARM64-NEXT:  .seh_nop
; ARM64-NEXT:  .seh_nop
; ARM64:       .seh_endprologue
; ARM64:       .seh_handlerdata
; ARM64:       .seh_endproc

; ARM64-LABEL: pfe_prefix_gs:
; ARM64:       .seh_proc pfe_prefix_gs
; ARM64-NEXT:  .seh_handler __GSHandlerCheck, @unwind, @except
; ARM64:       .seh_endprologue
; ARM64:       .seh_handlerdata
; ARM64:       .seh_endproc

; ARM64-LABEL: pfe_seh_gs:
; ARM64:       .seh_proc pfe_seh_gs
; ARM64-NEXT:  .seh_handler __GSHandlerCheck_SEH, @unwind, @except
; ARM64:       nop
; ARM64-NEXT:  nop
; ARM64-NEXT:  .seh_nop
; ARM64-NEXT:  .seh_nop
; ARM64:       .seh_endprologue
; ARM64:       .seh_handlerdata
; ARM64:       .seh_endproc

; ARM64EC-LABEL: "#pfe_gs":
; ARM64EC:       .seh_proc "#pfe_gs"
; ARM64EC-NEXT:  .seh_handler "#__GSHandlerCheck", @unwind, @except
; ARM64EC:       nop
; ARM64EC-NEXT:  nop
; ARM64EC-NEXT:  .seh_nop
; ARM64EC-NEXT:  .seh_nop
; ARM64EC:       .seh_endprologue

; UNWIND: Function: pfe_gs
; UNWIND: Routine: __GSHandlerCheck
; UNWIND: Function: pfe_prefix_gs
; UNWIND: Routine: __GSHandlerCheck
; UNWIND: Function: pfe_seh_gs
; UNWIND: Routine: __GSHandlerCheck_SEH

; UNWIND-EC: Function: #pfe_gs
; UNWIND-EC: Routine: #__GSHandlerCheck
; UNWIND-EC: Function: #pfe_prefix_gs
; UNWIND-EC: Routine: #__GSHandlerCheck
; UNWIND-EC: Function: #pfe_seh_gs
; UNWIND-EC: Routine: #__GSHandlerCheck_SEH
