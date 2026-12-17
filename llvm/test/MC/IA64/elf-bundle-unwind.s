// RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %s -o %t.o
// RUN: llvm-readobj --file-headers --sections --relocations --unwind %t.o | FileCheck %s --check-prefix=OBJ
// RUN: llvm-objdump -d -r %t.o | FileCheck %s --check-prefix=DISASM

// Test ELF64 IA-64 bundling, DV auto-stop insertion, relocations, and SCRA v1 unwind.
    .text
    .align 16
    .global elf_func
    .proc elf_func
elf_func:
    .prologue
    .save ar.pfs, r35
    alloc r35 = ar.pfs, 2, 3, 2, 0
    .fframe 32
    adds sp = -32, sp
    .save rp, r34
    mov r34 = b0 ;;
    .body
    addl r14 = @ltoffx(ext_var#), gp ;;
    ld8.mov r15 = [r14], ext_var# ;;
    (p6) add r8 = r32, r33
    (p7) sub r8 = r32, r33 ;;
    br.call.sptk.many b0 = ext_callee# ;;
    mov b0 = r34
    mov ar.pfs = r35
    .restore sp
    adds sp = 32, sp ;;
    br.ret.sptk.many b0 ;;
    .endp elf_func

// OBJ: Format: elf64-ia64-little
// OBJ: Machine: EM_IA_64 (0x32)
// OBJ: EF_IA_64_ABI64 (0x10)
// OBJ: Name: .IA_64.unwind
// OBJ: Type: SHT_IA_64_UNWIND
// OBJ: R_IA_64_LTOFF22X ext_var 0x0
// OBJ: R_IA_64_LDXMOV ext_var 0x0
// OBJ: R_IA_64_PCREL21B ext_callee 0x0
// OBJ: R_IA_64_SEGREL64LSB .text 0x0
// OBJ: R_IA_64_SEGREL64LSB .IA_64.unwind_info 0x0
// OBJ: Version: 1
// OBJ: P7: pfs_when(t=0)
// OBJ: P3: pfs_gr(gr=r35)
// OBJ: P7: mem_stack_f(t=3, size=2 [32B])
// OBJ: P7: rp_when(t=6)
// OBJ: P3: rp_gr(gr=r34)
// OBJ: B2: epilogue(t=5, ecount=0)

// DISASM: <elf_func>:
// DISASM: alloc r35 = ar.pfs, 0x0, 0x5, 0x2, 0x0
// DISASM: addl r14 = 0x0, r1 ;;
// DISASM: ld8 r15 = [r14]
// DISASM: R_IA_64_LTOFF22X	ext_var
// DISASM: R_IA_64_LDXMOV	ext_var
// DISASM: (p6) add r8 = r32, r33 ;;
// DISASM: (p7) sub r8 = r32, r33
// DISASM: br.call.sptk.many b0 = 0x0 ;;
// DISASM: br.ret.sptk.many b0 ;;
