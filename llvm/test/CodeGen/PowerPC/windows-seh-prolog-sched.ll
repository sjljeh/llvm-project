; REQUIRES: powerpc-registered-target
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; PPC::SEH_PrologEnd must act as a scheduling boundary so post-RA scheduling
; never hoists faulting body loads or nonvolatile register moves before
; .seh_endprologue.

declare void @ext_fn(i32)

define i32 @indirect_call_no_hoist(ptr %fn, i32 %x) {
; CHECK-LABEL: ..indirect_call_no_hoist:
; CHECK:       .seh_proc ..indirect_call_no_hoist
; CHECK-NOT:   lwz {{[0-9]+}}, 0(3)
; CHECK-NOT:   mr {{(1[4-9]|2[0-9]|30)}},
; CHECK:       .seh_endprologue
; CHECK:       lwz {{[0-9]+}}, 0(3)
; CHECK:       bctrl
; CHECK:       .seh_endproc
entry:
  %r = call i32 %fn(i32 %x)
  ret i32 %r
}

define i32 @preserve_arg_after_prolog(i32 %a, i32 %b) {
; CHECK-LABEL: ..preserve_arg_after_prolog:
; CHECK:       .seh_proc ..preserve_arg_after_prolog
; CHECK-NOT:   mr {{(1[4-9]|2[0-9]|30)}}, 4
; CHECK:       .seh_endprologue
; CHECK:       mr {{(1[4-9]|2[0-9]|30)}}, 4
; CHECK:       bl ..ext_fn
; CHECK:       .seh_endproc
entry:
  call void @ext_fn(i32 %a)
  ret i32 %b
}
