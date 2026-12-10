// RUN: llvm-mc -triple=ia64-pc-windows-msvc -filetype=obj %s -o %t.obj
// RUN: llvm-readobj --file-headers --relocations --unwind %t.obj | FileCheck %s --check-prefix=COFF
// RUN: llvm-objdump -d %t.obj | FileCheck %s --check-prefix=DISASM

// Test Windows IA-64 COFF relocations, trailing IMAGE_REL_IA64_ADDEND,
// Plabel COMDAT emission, and SCRA v3 .pdata/.xdata unwind tables.
    .global ext_sym
    .global ext_sdata
    .global ext_fn
    .global ext_handler

    .section .text, "ax", "progbits"
    .align 16
    .global .win_fn
    .global win_fn
    .proc .win_fn
    .personality ext_handler
.win_fn:
    .prologue
    .save ar.pfs, r35
    alloc r35 = ar.pfs, 2, 3, 2, 0
    .fframe 64
    adds sp = -64, sp
    .save rp, r34
    mov r34 = b0 ;;
    .spill 16
    adds r30 = 16, sp
    .save.g 0x1
    st8.spill [r30] = r4
    .body
    addl r14 = @gprel(ext_sdata + 16), gp
    addl r15 = @ltoff(ext_sym + 8), gp
    movl r16 = @gprel(ext_sym) ;;
    br.call.sptk.many b0 = ext_fn
    brl.call.sptk.many b0 = ext_fn ;;
    mov b0 = r34
    mov ar.pfs = r35
    .restore sp
    adds sp = 64, sp ;;
    br.ret.sptk.many b0 ;;
    .handlerdata
    data4 0xCAFEBABE
    .endp .win_fn

    .section .data, "aw", "progbits"
    data4 @imagerel(ext_sym)
    data4 @secrel(ext_sym)
    data8 @fptr(ext_fn)

// COFF: Format: COFF-IA64
// COFF: Machine: IMAGE_FILE_MACHINE_IA64 (0x200)
// COFF: IMAGE_REL_IA64_GPREL22 ext_sdata
// COFF: 0x10 IMAGE_REL_IA64_ADDEND
// COFF: IMAGE_REL_IA64_LTOFF22 ext_sym
// COFF: 0x8 IMAGE_REL_IA64_ADDEND
// COFF: IMAGE_REL_IA64_IMMGPREL64 ext_sym
// COFF: IMAGE_REL_IA64_PCREL21B ext_fn
// COFF: IMAGE_REL_IA64_PCREL60B ext_fn
// COFF: Section ({{.*}}) .data {
// COFF: IMAGE_REL_IA64_DIR32NB ext_sym
// COFF: IMAGE_REL_IA64_SECREL32 ext_sym
// COFF: IMAGE_REL_IA64_DIR64 ext_fn
// COFF: Section ({{.*}}) .rdata {
// COFF: IMAGE_REL_IA64_DIR64 .win_fn
// COFF: IMAGE_REL_IA64_DIR64 _gp
// COFF: Version: 3
// COFF: Flags: EHANDLER|UHANDLER (0x3)
// COFF: P7: spill_base(pspoff=8)
// COFF: P6: gr_mem(grmask=[r4])
// COFF: ExceptionHandler: ext_handler+0x0
// COFF: ExceptionHandlerData: 0xCAFEBABE

// DISASM: <.win_fn>:
// DISASM: movl r16 = 0x0 ;;
// DISASM: br.call.sptk.many b0 = 0x0
// DISASM: brl.call.sptk.many b0 = 0x0 ;;
// DISASM: br.ret.sptk.many b0 ;;
