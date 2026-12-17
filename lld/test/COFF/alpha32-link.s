# REQUIRES: alpha
# RUN: rm -rf %t && split-file %s %t

# RUN: llvm-lib /machine:alpha /def:%t/imp.def /out:%t/imp.lib
# RUN: llvm-mc -triple=alpha-pc-windows-msvc -filetype=obj %t/main.s -o %t/main.obj
# RUN: lld-link /machine:alpha /entry:start /subsystem:native /nodefaultlib /delayload:imp.dll %t/main.obj %t/imp.lib /out:%t/out.exe
# RUN: llvm-readobj --file-headers --coff-imports --coff-basereloc --unwind %t/out.exe | FileCheck %s
# RUN: llvm-readobj --hex-dump=.data %t/out.exe | FileCheck %s --check-prefix=DATA

# Also verify kernel-mode base address (bit 31 set) sign-extends REFQUAD to
# 0xFFFFFFFF8000xxxx and resolves REFHI/REFLO without range errors.
# RUN: lld-link /machine:alpha /base:0x80000000 /largeaddressaware /entry:start /subsystem:native /nodefaultlib %t/main.obj %t/imp.lib /out:%t/kernel.exe
# RUN: llvm-readobj --file-headers --hex-dump=.data %t/kernel.exe | FileCheck %s --check-prefix=KERN

# CHECK:      Format: COFF-Alpha
# CHECK:      Machine: IMAGE_FILE_MACHINE_ALPHA (0x184)
# CHECK:      Magic: 0x10B
# CHECK:      ImageBase: 0x400000
# CHECK:      SectionAlignment: 8192
# CHECK:      UnwindInformation [
# CHECK:        RuntimeFunction {
# CHECK-NEXT:     BeginAddress: 0x402000
# CHECK-NEXT:     EndAddress: 0x402014
# CHECK:        RuntimeFunction {
# CHECK-NEXT:     BeginAddress: 0x402020
# CHECK-NEXT:     EndAddress: 0x402024
# CHECK:      DelayImport {
# CHECK-NEXT:   Name: imp.dll
# CHECK:        Symbol: imp_fn
# CHECK:      BaseReloc [
# CHECK:        Type: HIGHADJ
# CHECK:        Type: LOW
# CHECK:        Type: HIGHLOW
# CHECK-NOT:    Type: DIR64

# DATA:       Hex dump of section '.data':
# DATA-NEXT:  0x00406000 00604000 00000000 00604000

# KERN:       ImageBase: 0x80000000
# KERN:       Hex dump of section '.data':
# KERN-NEXT:  0x80006000 00600080 ffffffff 00600080

#--- imp.def
LIBRARY imp.dll
EXPORTS
  imp_fn

#--- main.s
.text
.p2align 4
.globl start
start:
  ldah $0, data_sym($31)
  lda $0, data_sym($0)
  bsr $26, imp_fn
  bsr $26, second_fn
  ret
start_end:

.p2align 4
.globl second_fn
second_fn:
  ret
second_end:

.globl __delayLoadHelper2
__delayLoadHelper2:
  ret

.data
.p2align 3
.globl data_sym
data_sym:
  .quad data_sym
  .long data_sym

# Emit .pdata out of order so LLD must sort the 20-byte entries and sync relocs.
.section .pdata,"dr"
.p2align 2
  .long second_fn
  .long second_end
  .long 0
  .long 0
  .long second_fn
  .long start
  .long start_end
  .long 0
  .long 0
  .long start
