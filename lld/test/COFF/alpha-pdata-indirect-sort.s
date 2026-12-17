# REQUIRES: alpha
# RUN: split-file %s %t

# Alpha32 relocatable and /fixed: verify indirect intra-.pdata PrologEndAddress
# pointers (including low flag bits) are remapped when .pdata is sorted.
# RUN: llvm-mc -triple=alpha-pc-windows-msvc -filetype=obj %t/a32.s -o %t/a32.obj
# RUN: lld-link /machine:alpha /base:0x400000 /entry:primary_fn /subsystem:native \
# RUN:   /nodefaultlib /out:%t/a32.exe %t/a32.obj
# RUN: llvm-readobj --unwind --coff-basereloc %t/a32.exe | FileCheck %s --check-prefix=A32
# RUN: lld-link /machine:alpha /base:0x400000 /fixed /entry:primary_fn /subsystem:native \
# RUN:   /nodefaultlib /out:%t/a32_fixed.exe %t/a32.obj
# RUN: llvm-readobj --unwind %t/a32_fixed.exe | FileCheck %s --check-prefix=A32-FIXED

# Alpha64 relocatable and /fixed: verify 40-byte indirect .pdata remapping.
# RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %t/a64.s -o %t/a64.obj
# RUN: lld-link /machine:alpha64 /base:0x140000000 /entry:primary_fn /subsystem:native \
# RUN:   /nodefaultlib /out:%t/a64.exe %t/a64.obj
# RUN: llvm-readobj --unwind %t/a64.exe | FileCheck %s --check-prefix=A64
# RUN: lld-link /machine:alpha64 /base:0x140000000 /fixed /entry:primary_fn /subsystem:native \
# RUN:   /nodefaultlib /out:%t/a64_fixed.exe %t/a64.obj
# RUN: llvm-readobj --unwind %t/a64_fixed.exe | FileCheck %s --check-prefix=A64

# Pre-sort .pdata order: [late_fn (idx 0), primary_fn (idx 1), secondary_fn (idx 2)]
# Post-sort .pdata order: [primary_fn (idx 0, +0x0), secondary_fn (idx 1, +0x14/+0x28), late_fn (idx 2, +0x28/+0x50)]
# Secondary entry's PrologEndAddress originally pointed to old idx 1 (+0x14/+0x28),
# which after sorting MUST point to new idx 0 (+0x0), NOT itself (+0x14/+0x28)!

# A32:      UnwindInformation [
# A32-NEXT:   RuntimeFunction {
# A32-NEXT:     BeginAddress: 0x402000
# A32-NEXT:     EndAddress: 0x402010
# A32:          PrologEndAddress: 0x402004
# A32-NEXT:   }
# A32-NEXT:   RuntimeFunction {
# A32-NEXT:     BeginAddress: 0x402010
# A32-NEXT:     EndAddress: 0x402020
# A32:          PrologEndAddress: 0x404000
# A32-NEXT:   }
# A32-NEXT:   RuntimeFunction {
# A32-NEXT:     BeginAddress: 0x402020
# A32-NEXT:     EndAddress: 0x402030
# A32:          PrologEndAddress: 0x402020
# A32-NEXT:   }
# A32-NEXT: ]

# A32-FIXED:      UnwindInformation [
# A32-FIXED-NEXT:   RuntimeFunction {
# A32-FIXED-NEXT:     BeginAddress: 0x402000
# A32-FIXED-NEXT:     EndAddress: 0x402010
# A32-FIXED:          PrologEndAddress: 0x402004
# A32-FIXED-NEXT:   }
# A32-FIXED-NEXT:   RuntimeFunction {
# A32-FIXED-NEXT:     BeginAddress: 0x402010
# A32-FIXED-NEXT:     EndAddress: 0x402020
# A32-FIXED:          PrologEndAddress: 0x404000
# A32-FIXED-NEXT:   }
# A32-FIXED-NEXT:   RuntimeFunction {
# A32-FIXED-NEXT:     BeginAddress: 0x402020
# A32-FIXED-NEXT:     EndAddress: 0x402030
# A32-FIXED:          PrologEndAddress: 0x402020
# A32-FIXED-NEXT:   }
# A32-FIXED-NEXT: ]

# A64:      UnwindInformation [
# A64-NEXT:   RuntimeFunction {
# A64-NEXT:     BeginAddress: 0x140002000
# A64-NEXT:     EndAddress: 0x140002010
# A64:          PrologEndAddress: 0x140002004
# A64-NEXT:   }
# A64-NEXT:   RuntimeFunction {
# A64-NEXT:     BeginAddress: 0x140002010
# A64-NEXT:     EndAddress: 0x140002020
# A64:          PrologEndAddress: 0x140004001
# A64-NEXT:   }
# A64-NEXT:   RuntimeFunction {
# A64-NEXT:     BeginAddress: 0x140002020
# A64-NEXT:     EndAddress: 0x140002030
# A64:          PrologEndAddress: 0x140002020
# A64-NEXT:   }
# A64-NEXT: ]

#--- a32.s
        .text
        .p2align 4
        .globl primary_fn
primary_fn:
        lda $30, -16($30)
primary_prolog_end:
        lda $30, 16($30)
        ret
        nop
primary_end:

        .p2align 4
secondary_fn:
        ret
        nop
        nop
        nop
secondary_end:

        .p2align 4
late_fn:
        ret
        nop
        nop
        nop
late_end:

        .section .pdata,"dr"
        .p2align 2
pdata_late:
        .long late_fn
        .long late_end
        .long 0
        .long 0
        .long late_fn
pdata_primary:
        .long primary_fn
        .long primary_end
        .long 0
        .long 0
        .long primary_prolog_end
pdata_secondary:
        .long secondary_fn
        .long secondary_end
        .long 0
        .long 0
        .long pdata_primary

#--- a64.s
        .text
        .p2align 4
        .globl primary_fn
primary_fn:
        lda $30, -16($30)
primary_prolog_end:
        lda $30, 16($30)
        ret
        nop
primary_end:

        .p2align 4
secondary_fn:
        ret
        nop
        nop
        nop
secondary_end:

        .p2align 4
late_fn:
        ret
        nop
        nop
        nop
late_end:

        .section .pdata,"dr"
        .p2align 3
pdata_late:
        .quad late_fn
        .quad late_end
        .quad 0
        .quad 0
        .quad late_fn
pdata_primary:
        .quad primary_fn
        .quad primary_end
        .quad 0
        .quad 0
        .quad primary_prolog_end
pdata_secondary:
        .quad secondary_fn
        .quad secondary_end
        .quad 0
        .quad 0
        .quad pdata_primary + 1
