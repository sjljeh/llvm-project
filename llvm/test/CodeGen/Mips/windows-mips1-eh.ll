; RUN: llc -mtriple=mipsel-pc-windows-msvc19.33 -mcpu=r3000 -O2 < %s | FileCheck %s --check-prefix=MIPS1-NTUW
; RUN: llc -mtriple=mipsel-pc-windows-msvc19.33 -mcpu=r3000 -O2 -filetype=obj < %s -o %t.r3000.obj
; RUN: %python %llvm_src_root/utils/ntuw-check.py %t.r3000.obj | FileCheck %s --check-prefix=EVERYPC
; RUN: llc -mtriple=mipsel-pc-windows-msvc19.33 -mcpu=mips32r2 -mattr=+fp64 -O2 < %s | FileCheck %s --check-prefix=FP64-NTUW

; Verify MIPS I (r3000) split swc1/lwc1 CSR spills and -mfp64 (FGR64 / sdc164)
; under MSVC 13.0+ NTUW unwinding and C++ EH (__CxxFrameHandler3).

declare double @callee(double)
declare void @dtor(ptr) nounwind
declare i32 @__CxxFrameHandler3(...)

; Both swc1 halves of callee-saved $f20/$f21 must be marked FrameSetup so that
; UnwindHelp initialization stays after .seh_endprologue.
; MIPS1-NTUW-LABEL: mips1_cxx_eh:
; MIPS1-NTUW:         swc1 $f20,
; MIPS1-NTUW-NEXT:    swc1 $f21,
; MIPS1-NTUW-NEXT:    .seh_save_fpr $f20,
; MIPS1-NTUW:         .seh_endprologue
; MIPS1-NTUW:         addiu ${{[0-9]+}}, $zero, -2
; MIPS1-NTUW:         lwc1 $f20,
; MIPS1-NTUW-NEXT:    lwc1 $f21,
; MIPS1-NTUW-NEXT:    .seh_same_fpr $f20
define double @mips1_cxx_eh(double %x) personality ptr @__CxxFrameHandler3 {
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

; On MIPS I under NTUW, adjacent swc1/lwc1 pairs synthesize 8-byte FPR rules.
; MIPS1-NTUW-LABEL: fp_csr_ntuw:
; MIPS1-NTUW:         swc1 $f20,
; MIPS1-NTUW-NEXT:    swc1 $f21,
; MIPS1-NTUW-NEXT:    .seh_save_fpr $f20,
; MIPS1-NTUW:         .seh_endprologue
; MIPS1-NTUW:         lwc1 $f20,
; MIPS1-NTUW-NEXT:    lwc1 $f21,
; MIPS1-NTUW-NEXT:    .seh_same_fpr $f20

; Under -mfp64, FGR64 / SDC164 / LDC164 synthesize FPR rules cleanly.
; FP64-NTUW-LABEL: fp_csr_ntuw:
; FP64-NTUW:         sdc1 $f20,
; FP64-NTUW-NEXT:    .seh_save_fpr $f20,
; FP64-NTUW:         .seh_endprologue
; FP64-NTUW:         ldc1 $f20,
; FP64-NTUW-NEXT:    .seh_same_fpr $f20
define double @fp_csr_ntuw(double %x) {
  %a = call double @callee(double %x)
  %b = call double @callee(double %a)
  %s = fadd double %a, %b
  %r = fadd double %s, %x
  ret double %r
}

; EVERYPC: 0 bad
