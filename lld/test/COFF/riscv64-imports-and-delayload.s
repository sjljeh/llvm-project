# REQUIRES: riscv
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc %t/dll.s -o %t/dll.obj
# RUN: lld-link /machine:riscv64 /dll /noentry /export:dll_func /out:%t/foo.dll /implib:%t/foo.lib %t/dll.obj
# RUN: llvm-readobj --file-headers --coff-exports %t/foo.dll | FileCheck %s --check-prefix=DLL

# Regular DLL import (ImportThunkChunkRISCV64: auipc t3; ld t3; jr t3)
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc %t/app.s -o %t/app.obj
# RUN: lld-link /machine:riscv64 /entry:main /subsystem:console /out:%t/app.exe %t/app.obj %t/foo.lib
# RUN: llvm-readobj --coff-imports --coff-basereloc %t/app.exe | FileCheck %s --check-prefix=IMP
# RUN: llvm-objdump --no-print-imm-hex -d %t/app.exe | FileCheck %s --check-prefix=IMP-DISASM

# Delay-load import (ThunkChunkRISCV64 + TailMergeChunkRISCV64 + .pdata)
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc %t/delay.s -o %t/delay.obj
# RUN: lld-link /machine:riscv64 /entry:main /subsystem:console /delayload:foo.dll /out:%t/delay.exe %t/delay.obj %t/foo.lib
# RUN: llvm-readobj --coff-imports --coff-basereloc --sections %t/delay.exe | FileCheck %s --check-prefix=DELAY
# RUN: llvm-objdump --no-print-imm-hex -d %t/delay.exe | FileCheck %s --check-prefix=DELAY-DISASM

# DLL:      Machine: IMAGE_FILE_MACHINE_RISCV64 (0x5064)
# DLL:      ImageBase: 0x180000000
# DLL:      Export {
# DLL-NEXT:   Ordinal: 1
# DLL-NEXT:   Name: dll_func
# DLL-NEXT:   RVA: 0x1000
# DLL-NEXT: }

# IMP:      Import {
# IMP-NEXT:   Name: foo.dll
# IMP:        Symbol: dll_func (0)
# IMP:      }
# IMP:      BaseReloc [
# IMP-NOT:    Page RVA: 0x1000
# IMP:      ]

# IMP-DISASM:      0000000140001000 <.text>:
# IMP-DISASM:      auipc t3, {{.*}}
# IMP-DISASM-NEXT: ld t3, {{.*}}(t3)
# IMP-DISASM-NEXT: jr t3

# DELAY:      Name: .pdata
# DELAY:      DelayImport {
# DELAY-NEXT:   Name: foo.dll
# DELAY:        Symbol: dll_func (0)
# DELAY:      }
# DELAY:      BaseReloc [
# DELAY-NOT:    Page RVA: 0x1000
# DELAY:      ]

# Verify import thunk (12 B), per-symbol delay thunk (16 B), and tail-merge helper (172 B, 144 B frame).
# DELAY-DISASM:      auipc t3, {{.*}}
# DELAY-DISASM-NEXT: ld t3, {{.*}}(t3)
# DELAY-DISASM-NEXT: jr t3
# DELAY-DISASM-NEXT: auipc t3, {{.*}}
# DELAY-DISASM-NEXT: addi t3, t3, {{.*}}
# DELAY-DISASM-NEXT: auipc t2, {{.*}}
# DELAY-DISASM-NEXT: jr {{.*}}(t2)
# DELAY-DISASM:      addi sp, sp, -144
# DELAY-DISASM-NEXT: sd ra, 136(sp)
# DELAY-DISASM-NEXT: sd a0, 0(sp)
# DELAY-DISASM-NEXT: sd a1, 8(sp)
# DELAY-DISASM-NEXT: sd a2, 16(sp)
# DELAY-DISASM-NEXT: sd a3, 24(sp)
# DELAY-DISASM-NEXT: sd a4, 32(sp)
# DELAY-DISASM-NEXT: sd a5, 40(sp)
# DELAY-DISASM-NEXT: sd a6, 48(sp)
# DELAY-DISASM-NEXT: sd a7, 56(sp)
# DELAY-DISASM-NEXT: fsd fa0, 64(sp)
# DELAY-DISASM-NEXT: fsd fa1, 72(sp)
# DELAY-DISASM-NEXT: fsd fa2, 80(sp)
# DELAY-DISASM-NEXT: fsd fa3, 88(sp)
# DELAY-DISASM-NEXT: fsd fa4, 96(sp)
# DELAY-DISASM-NEXT: fsd fa5, 104(sp)
# DELAY-DISASM-NEXT: fsd fa6, 112(sp)
# DELAY-DISASM-NEXT: fsd fa7, 120(sp)
# DELAY-DISASM-NEXT: mv a1, t3
# DELAY-DISASM-NEXT: auipc a0, {{.*}}
# DELAY-DISASM-NEXT: addi a0, a0, {{.*}}
# DELAY-DISASM-NEXT: auipc t3, {{.*}}
# DELAY-DISASM-NEXT: jalr {{.*}}(t3)
# DELAY-DISASM-NEXT: mv t3, a0
# DELAY-DISASM-NEXT: fld fa7, 120(sp)
# DELAY-DISASM-NEXT: fld fa6, 112(sp)
# DELAY-DISASM-NEXT: fld fa5, 104(sp)
# DELAY-DISASM-NEXT: fld fa4, 96(sp)
# DELAY-DISASM-NEXT: fld fa3, 88(sp)
# DELAY-DISASM-NEXT: fld fa2, 80(sp)
# DELAY-DISASM-NEXT: fld fa1, 72(sp)
# DELAY-DISASM-NEXT: fld fa0, 64(sp)
# DELAY-DISASM-NEXT: ld a7, 56(sp)
# DELAY-DISASM-NEXT: ld a6, 48(sp)
# DELAY-DISASM-NEXT: ld a5, 40(sp)
# DELAY-DISASM-NEXT: ld a4, 32(sp)
# DELAY-DISASM-NEXT: ld a3, 24(sp)
# DELAY-DISASM-NEXT: ld a2, 16(sp)
# DELAY-DISASM-NEXT: ld a1, 8(sp)
# DELAY-DISASM-NEXT: ld a0, 0(sp)
# DELAY-DISASM-NEXT: ld ra, 136(sp)
# DELAY-DISASM-NEXT: addi sp, sp, 144
# DELAY-DISASM-NEXT: jr t3

#--- dll.s
  .option norvc
  .text
  .globl dll_func
dll_func:
  li a0, 42
  ret

#--- app.s
  .option norvc
  .text
  .globl main
main:
  call dll_func
  ld t0, __imp_dll_func
  ret

#--- delay.s
  .option norvc
  .text
  .globl main
main:
  call dll_func
  ret

  .globl __delayLoadHelper2
__delayLoadHelper2:
  ret
