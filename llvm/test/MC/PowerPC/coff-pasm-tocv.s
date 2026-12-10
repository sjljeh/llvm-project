# REQUIRES: powerpc-registered-target
# RUN: llvm-mc -triple=powerpcle-pc-windows-msvc -filetype=obj %s -o %t.obj
# RUN: llvm-readobj --sections --relocations --expand-relocs %t.obj | FileCheck %s

# Test PASM [tocv] (IMAGE_REL_PPC_TOCREL16 | IMAGE_REL_PPC_TOCDEFN = 0x0808)
# and .tocd section flags (0xC0400040: CNT_INITIALIZED_DATA | READ | WRITE | ALIGN_8BYTES).

    .tocd
my_toc_var:
    .long 0x12345678

    .text
    .globl ..read_tocv
..read_tocv:
    lwz r.3, [tocv]my_toc_var(r.toc)
    lwz r.4, [toc]ext_sym(r.toc)
    blr

# CHECK:      Section {
# CHECK:        Name: .tocd
# CHECK:        Characteristics [ (0xC0400040)
# CHECK:          IMAGE_SCN_ALIGN_8BYTES
# CHECK:          IMAGE_SCN_CNT_INITIALIZED_DATA
# CHECK:          IMAGE_SCN_MEM_READ
# CHECK:          IMAGE_SCN_MEM_WRITE
# CHECK:        ]
# CHECK:      Relocations [
# CHECK:        Section ({{[0-9]+}}) .text {
# CHECK:          Relocation {
# CHECK:            Offset: 0x0
# CHECK:            Type: IMAGE_REL_PPC_TOCREL16{{.*}} (2056)
# CHECK:            Symbol: my_toc_var
# CHECK:          }
# CHECK:          Relocation {
# CHECK:            Offset: 0x4
# CHECK:            Type: IMAGE_REL_PPC_TOCREL16 (8)
# CHECK:            Symbol: ext_sym
# CHECK:          }
# CHECK:        }
# CHECK:      ]
