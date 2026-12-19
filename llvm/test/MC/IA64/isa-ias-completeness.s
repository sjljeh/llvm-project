// RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %s -o %t.o
// RUN: llvm-objdump -d %t.o | FileCheck --check-prefix=DISASM %s
// RUN: llvm-readobj -r --unwind %t.o | FileCheck --check-prefix=UNWIND %s
// RUN: llvm-ias -N so -F COFF32_PLUS -o %t.obj %s
// RUN: llvm-readobj --sections --unwind %t.obj | FileCheck --check-prefix=COFF %s

// DISASM: mov r14 = cpuid[r15]
// DISASM: mov r14 = rr[r15]
// DISASM: mov msr[r15] = r14
// DISASM: itr.d dtr[r15] = r14
// DISASM: thash r14 = r15
// DISASM: ttag r14 = r15
// DISASM: tpa r14 = r15
// DISASM: tak r14 = r15
// DISASM: fpma.s0 f8 = f9, f10, f11
// DISASM: fpcmp.eq.s0 f8 = f9, f10
// DISASM: fpmerge.s f8 = f9, f10
// DISASM: fprcpa.s0 f8, p6 = f9, f10
// DISASM: pshladd2 r14 = r15, 0x2, r16
// DISASM: pshr2 r14 = r15, r16
// DISASM: br.cond.sptk.few.clr
// DISASM: br.ia.sptk.few

// UNWIND: .rela.IA_64.unwind_info
// UNWIND: R_IA_64_LTOFF_FPTR64LSB ext_personality
// UNWIND: P10: abi
// UNWIND: P5: frgr_mem
// COFF: Name: .sdata
// COFF: P10: abi
// COFF: P5: frgr_mem

    .text
    .align 32
    .proc test_isa_ias#
    .global test_isa_ias#
    .personality ext_personality
test_isa_ias:
.Lstart:
    .prologue
    .unwabi @nt, 0
    .save ar.pfs, r34
    alloc r34 = ar.pfs, 2, 2, 0, 0
    .fframe 32
    adds sp = -32, sp ;;
    .spill 16
    .save.gf 0x1, 0x1
    .mem.offset 0, 0
    .reg.val r15, 0
    .body
    mov r14 = cpuid[r15] ;;
    mov r14 = rr[r15] ;;
    mov msr[r15] = r14 ;;
    itr.d dtr[r15] = r14 ;;
    thash r14 = r15
    ttag r14 = r15 ;;
    tpa r14 = r15
    tak r14 = r15 ;;
    fpma.s0 f8 = f9, f10, f11
    fpcmp.eq.s0 f8 = f9, f10 ;;
    fpmerge.s f8 = f9, f10
    fprcpa.s0 f8, p6 = f9, f10 ;;
    pshladd2 r14 = r15, 2, r16
    pshr2 r14 = r15, r16 ;;
    fclass.m p6, p7 = f8, @zero | @inf | @qnan | @snan ;;
    mux1 r14 = r15, @rev ;;
    mov ar.lc = r14
    mov ar.bspstore = r15 ;;
    (p6) br.cond.sptk.few.clr .Ldone ;;
    br.ia.sptk.few b1 ;;
.Ldone:
    adds sp = 32, sp
    mov ar.pfs = r34 ;;
    br.ret.sptk.many b0 ;;
    .endp test_isa_ias#

    .sdata
    .align 16
fp_consts:
    real4 1.5
    real8 -2.25
    real10 3.5
    real16 4.0
    data4 @slotcount(.Lstart, .Ldone)
