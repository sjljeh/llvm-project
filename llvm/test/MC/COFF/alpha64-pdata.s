# REQUIRES: alpha-registered-target
# Verify that legacy Alpha64 COFF emits 40-byte IMAGE_ALPHA64_RUNTIME_FUNCTION_ENTRY
# records (5x 8-byte IMAGE_REL_ALPHA_REFQUAD) in .pdata, while legacy Alpha32
# (TASO) keeps 20-byte records (5x 4-byte IMAGE_REL_ALPHA_REFLONG).

# RUN: llvm-mc -triple=alpha-pc-windows-msvc12.0 -filetype=obj %s -o %t64.obj
# RUN: llvm-readobj --file-headers --sections --relocations %t64.obj \
# RUN:   | FileCheck %s --check-prefix=ALPHA64

# RUN: llvm-mc -triple=alpha-pc-windows-msvc12.0 -target-abi=taso -mattr=+taso \
# RUN:   -filetype=obj %s -o %t32.obj
# RUN: llvm-readobj --file-headers --sections --relocations %t32.obj \
# RUN:   | FileCheck %s --check-prefix=ALPHA32

	.text
	.globl foo
foo:
	.seh_proc foo
	.seh_handler my_handler, @unwind, @except
	lda $30, -16($30)
	.seh_endprologue
	lda $30, 16($30)
	ret $31, ($26), 1
	.seh_handlerdata
	.long 0
	.text
	.seh_endproc

# ALPHA64:      Machine: IMAGE_FILE_MACHINE_ALPHA64 (0x284)
# ALPHA64:      Name: .pdata
# ALPHA64-NEXT: VirtualSize: 0x0
# ALPHA64-NEXT: VirtualAddress: 0x0
# ALPHA64-NEXT: RawDataSize: 0x28
# ALPHA64:      Section ({{[0-9]+}}) .pdata {
# ALPHA64-NEXT:   0x0 IMAGE_REL_ALPHA_REFQUAD
# ALPHA64-NEXT:   0x8 IMAGE_REL_ALPHA_REFQUAD
# ALPHA64-NEXT:   0x10 IMAGE_REL_ALPHA_REFQUAD my_handler
# ALPHA64-NEXT:   0x18 IMAGE_REL_ALPHA_REFQUAD
# ALPHA64-NEXT:   0x20 IMAGE_REL_ALPHA_REFQUAD
# ALPHA64-NEXT: }

# ALPHA32:      Machine: IMAGE_FILE_MACHINE_ALPHA (0x184)
# ALPHA32:      Name: .pdata
# ALPHA32-NEXT: VirtualSize: 0x0
# ALPHA32-NEXT: VirtualAddress: 0x0
# ALPHA32-NEXT: RawDataSize: 0x14
# ALPHA32:      Section ({{[0-9]+}}) .pdata {
# ALPHA32-NEXT:   0x0 IMAGE_REL_ALPHA_REFLONG
# ALPHA32-NEXT:   0x4 IMAGE_REL_ALPHA_REFLONG
# ALPHA32-NEXT:   0x8 IMAGE_REL_ALPHA_REFLONG my_handler
# ALPHA32-NEXT:   0xC IMAGE_REL_ALPHA_REFLONG
# ALPHA32-NEXT:   0x10 IMAGE_REL_ALPHA_REFLONG
# ALPHA32-NEXT: }
