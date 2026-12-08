; RUN: llc -mtriple=mipsel-pc-windows-msvc12.0 -mcpu=r3000 -O2 < %s | FileCheck %s

; Verify MIPS I (r3000) split swc1 CSR spills under legacy NT 4.0 C++ EH:
; both swc1 halves must carry MachineInstr::FrameSetup so UnwindHelp clearing
; stores are inserted after all CSR spills and after .seh_endprologue.

declare double @callee(double)
declare void @dtor(ptr) nounwind
declare i32 @__CxxFrameHandler(...)

; CHECK-LABEL: mips1_cxx_eh_nt4:
; CHECK:         swc1 $f20,
; CHECK-NEXT:    swc1 $f21,
; CHECK:         .seh_endprologue
; CHECK:         sw $zero,
; CHECK:         lwc1 $f20,
; CHECK-NEXT:    lwc1 $f21,
define double @mips1_cxx_eh_nt4(double %x) personality ptr @__CxxFrameHandler {
entry:
  %obj = alloca i32, align 4
  %y = invoke double @callee(double %x)
          to label %cont unwind label %ehcleanup

cont:
  %z = invoke double @callee(double %y)
          to label %done unwind label %ehcleanup

done:
  %s = fadd double %x, %z
  call void @dtor(ptr %obj)
  ret double %s

ehcleanup:
  %cp = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}
