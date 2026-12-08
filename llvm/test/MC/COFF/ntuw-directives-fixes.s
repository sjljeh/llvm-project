# REQUIRES: mips-registered-target
# RUN: split-file %s %t
# RUN: llvm-mc -triple mipsel-pc-windows-msvc19.33 %t/valid.s | FileCheck %s --check-prefix=ASM
# RUN: llvm-mc -triple mipsel-pc-windows-msvc19.33 -filetype=obj %t/valid.s -o %t.obj
# RUN: llvm-readobj --unwind %t.obj | FileCheck %s --check-prefix=UNWIND
# RUN: not llvm-mc -triple mipsel-pc-windows-msvc19.33 -filetype=obj %t/errors.s -o /dev/null 2>&1 \
# RUN:   | FileCheck %t/errors.s --check-prefix=ERR
# RUN: not llvm-mc -triple mipsel-pc-windows-msvc12.0 -filetype=obj %t/unclosed.s -o /dev/null 2>&1 \
# RUN:   | FileCheck %s --check-prefix=UNCLOSED
# RUN: not llvm-mc -triple mipsel-pc-windows-msvc19.33 -filetype=obj %t/unclosed.s -o /dev/null 2>&1 \
# RUN:   | FileCheck %s --check-prefix=UNCLOSED

# ASM: .seh_return_from $ra, 0

# UNWIND: Opcode: RETURN_FROM_GPR
# UNWIND: Register: $31 (31)
# UNWIND: Operand: 0

#--- valid.s
	.set	noreorder
	.text
	.globl	f
f:
	.seh_proc f
	.seh_return_from $ra
	.seh_endprologue
	jr	$ra
	nop
	.seh_endproc

#--- errors.s
	.set	noreorder
	.text
bad:
	.seh_proc bad
# ERR: [[#@LINE+1]]:{{[0-9]+}}: error:
	.seh_return_from $ra,
# ERR: [[#@LINE+1]]:{{[0-9]+}}: error: expected an integer register
	.seh_establisher $cfa, 0
	.seh_endprologue
	nop
	.seh_startepilogue
# ERR: [[#@LINE+1]]:{{[0-9]+}}: error: can't split into a new chained region (.seh_splitchained) in the middle of an epilogue in bad
	.seh_splitchained
	jr	$ra
	nop
	.seh_endepilogue
	.seh_endproc

#--- unclosed.s
	.set	noreorder
	.text
unclosed_fn:
	.seh_proc unclosed_fn
	nop
next_fn:
# UNCLOSED: error: Starting a function before ending the previous one!
	.seh_proc next_fn
	.seh_endprologue
	jr	$ra
	nop
	.seh_endproc
