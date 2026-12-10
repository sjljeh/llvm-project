; Verify the Alpha CodeGen New Pass Manager (NPM) pipeline tree and end-to-end
; assembly & object code generation across ELF, Windows Alpha32 TASO, Windows
; Alpha64, and Windows NTUW triples.

; RUN: llc -enable-new-pm -mtriple=alpha-unknown-linux-gnu -O2 -print-pipeline-passes=tree < %s 2>&1 \
; RUN:   | FileCheck %s --check-prefix=COMMON --implicit-check-not=alpha-winehstate
; RUN: llc -enable-new-pm -mtriple=alpha-pc-windows-msvc -target-abi=taso -O2 -print-pipeline-passes=tree < %s 2>&1 \
; RUN:   | FileCheck %s --check-prefixes=COMMON,WIN,WIN-LEGACY
; RUN: llc -enable-new-pm -mtriple=alpha-pc-windows-msvc19.33 -target-abi=taso -O2 -print-pipeline-passes=tree < %s 2>&1 \
; RUN:   | FileCheck %s --check-prefixes=COMMON,WIN --implicit-check-not=alpha-winehstate

; End-to-end NPM assembly and object emission tests.
; RUN: llc -enable-new-pm -mtriple=alpha-unknown-linux-gnu -mcpu=ev4 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=ASM,ELF-ASM
; RUN: llc -enable-new-pm -mtriple=alpha-unknown-linux-gnu -mcpu=ev4 -O2 -filetype=obj < %s -o /dev/null
; RUN: llc -enable-new-pm -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev4 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=ASM,COFF-ASM
; RUN: llc -enable-new-pm -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev4 -O2 -filetype=obj < %s -o /dev/null
; RUN: llc -enable-new-pm -mtriple=alpha-pc-windows-msvc -mcpu=ev4 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=ASM,COFF-ASM
; RUN: llc -enable-new-pm -mtriple=alpha-pc-windows-msvc -mcpu=ev4 -O2 -filetype=obj < %s -o /dev/null
; RUN: llc -enable-new-pm -mtriple=alpha-pc-windows-msvc19.33 -target-abi=taso -mcpu=ev4 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=ASM,COFF-ASM,NTUW-ASM
; RUN: llc -enable-new-pm -mtriple=alpha-pc-windows-msvc19.33 -target-abi=taso -mcpu=ev4 -O2 -filetype=obj < %s -o /dev/null

; COMMON: require<MachineModuleAnalysis>
; COMMON-NEXT: require<profile-summary>
; COMMON-NEXT: require<collector-metadata>
; COMMON-NEXT: require<runtime-libcall-info>
; COMMON-NEXT: require<libcall-lowering-info>
; COMMON-NEXT: function
; COMMON-NEXT:   objc-arc-contract
; COMMON-NEXT: pre-isel-intrinsic-lowering
; COMMON-NEXT: function
; COMMON-NEXT:   expand-ir-insts<O2>
; COMMON-NEXT:   atomic-expand
; COMMON-NEXT:   verify
; COMMON-NEXT:   loop
; COMMON-NEXT:     canon-freeze
; COMMON-NEXT:     loop-reduce
; COMMON-NEXT:   gc-lowering
; COMMON-NEXT: shadow-stack-gc-lowering
; COMMON-NEXT: function
; COMMON-NEXT:   unreachableblockelim
; COMMON-NEXT:   consthoist
; COMMON-NEXT:   replace-with-veclib
; COMMON-NEXT:   partially-inline-libcalls
; COMMON-NEXT:   ee-instrument<post-inline>
; COMMON-NEXT:   scalarize-masked-mem-intrin
; COMMON-NEXT:   expand-reductions
; COMMON-NEXT:   codegenprepare
; COMMON-NEXT:   sjlj-eh-prepare
; WIN-NEXT:   win-eh-prepare
; COMMON-NEXT:   dwarf-eh-prepare
; WIN-LEGACY-NEXT:   alpha-winehstate
; COMMON-NEXT:   inline-asm-prepare
; COMMON-NEXT:   safe-stack
; COMMON-NEXT:   stack-protector
; COMMON-NEXT:   verify
; COMMON-NEXT: alpha-asm-printer-begin
; COMMON-NEXT: function
; COMMON-NEXT:   machine-function
; COMMON-NEXT:     alpha-isel
; COMMON-NEXT:     finalize-isel
; COMMON-NEXT:     early-tailduplication
; COMMON-NEXT:     opt-phis
; COMMON-NEXT:     stack-coloring
; COMMON-NEXT:     localstackalloc
; COMMON-NEXT:     dead-mi-elimination
; COMMON-NEXT:     early-ifcvt
; COMMON-NEXT:     machine-combiner
; COMMON-NEXT:     early-machinelicm
; COMMON-NEXT:     machine-cse
; COMMON-NEXT:     machine-sink
; COMMON-NEXT:     peephole-opt
; COMMON-NEXT:     dead-mi-elimination
; COMMON-NEXT:     detect-dead-lanes
; COMMON-NEXT:     init-undef
; COMMON-NEXT:     process-implicit-defs
; COMMON-NEXT:     unreachable-mbb-elimination
; COMMON-NEXT:     require<live-intervals>
; COMMON-NEXT:     require<machine-loops>
; COMMON-NEXT:     phi-node-elimination
; COMMON-NEXT:     two-address-instruction
; COMMON-NEXT:     register-coalescer
; COMMON-NEXT:     rename-independent-subregs
; COMMON-NEXT:     machine-scheduler
; COMMON-NEXT:     greedy<all>
; COMMON-NEXT:     virt-reg-rewriter
; COMMON-NEXT:     regalloc-scoring
; COMMON-NEXT:     stack-slot-coloring
; COMMON-NEXT:     machine-cp
; COMMON-NEXT:     machinelicm
; COMMON-NEXT:     remove-redundant-debug-values
; COMMON-NEXT:     fixup-statepoint-caller-saved
; COMMON-NEXT:     postra-machine-sink
; COMMON-NEXT:     shrink-wrap
; COMMON-NEXT:     prolog-epilog
; COMMON-NEXT:     machine-latecleanup
; COMMON-NEXT:     branch-folder
; COMMON-NEXT:     tailduplication
; COMMON-NEXT:     machine-cp
; COMMON-NEXT:     post-ra-pseudos
; COMMON-NEXT:     postmisched
; COMMON-NEXT:     block-placement<no-tail-merge>
; COMMON-NEXT:     fentry-insert
; COMMON-NEXT:     xray-instrumentation
; COMMON-NEXT:     patchable-function
; COMMON-NEXT:     alpha-expand-pseudo
; COMMON-NEXT:     funclet-layout
; COMMON-NEXT:     remove-loads-into-fake-uses
; COMMON-NEXT:     stackmap-liveness
; COMMON-NEXT:     live-debug-values
; COMMON-NEXT:     machine-sanmd
; COMMON-NEXT:     stack-frame-layout
; COMMON-NEXT:     alpha-branch-selector
; COMMON-NEXT:     alpha-trap-shadow
; COMMON-NEXT:     alpha-llrp
; COMMON-NEXT:     verify
; COMMON-NEXT:     alpha-asm-printer
; COMMON-NEXT:   free-machine-function
; COMMON-NEXT: alpha-asm-printer-end

declare i64 @callee(i64)

define i64 @atomic_add64(ptr %p, i64 %v) {
; ASM-LABEL: atomic_add64:
; ASM:       ldq_l
; ASM:       addq
; ASM:       stq_c
; ASM:       beq $28,
; ASM:       ret
  %r = atomicrmw add ptr %p, i64 %v seq_cst
  ret i64 %r
}

define double @fp_trap_shadow(double %a, double %b) {
; ASM-LABEL: fp_trap_shadow:
; ASM:       addt/su
; ASM:       trapb
; ASM:       ret
  %r = fadd double %a, %b
  ret double %r
}

define i64 @call_and_branch(i64 %x) {
; ASM-LABEL: call_and_branch:
; NTUW-ASM:  .seh_set_cfa
; NTUW-ASM:  .seh_save_gpr $26,
; COFF-ASM:  .seh_endprologue
; ELF-ASM:   !literal
; ELF-ASM:   !gpdisp
; COFF-ASM:  bsr $26,$callee..ng
; ASM:       ret
entry:
  %c = icmp sgt i64 %x, 0
  br i1 %c, label %then, label %else

then:
  %v = call i64 @callee(i64 %x)
  %v1 = add i64 %v, 1
  br label %exit

else:
  %n = sub i64 0, %x
  br label %exit

exit:
  %r = phi i64 [ %v1, %then ], [ %n, %else ]
  ret i64 %r
}
