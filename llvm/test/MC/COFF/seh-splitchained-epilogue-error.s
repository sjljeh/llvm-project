// RUN: not llvm-mc -triple x86_64-pc-windows-msvc -filetype=obj %s -o /dev/null 2>&1 | FileCheck %s

	.text
	.globl f
f:
	.seh_proc f
	.seh_endprologue
	nop
	.seh_startepilogue
// CHECK: :[[#@LINE+1]]:2: error: can't split into a new chained region (.seh_splitchained) in the middle of an epilogue in f
	.seh_splitchained
	ret
	.seh_endepilogue
	.seh_endproc
