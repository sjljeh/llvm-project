# RUN: llvm-mc -filetype=asm < %s -triple i686-windows-msvc | FileCheck %s --check-prefix=ASM
# RUN: llvm-mc -filetype=obj < %s -triple i686-windows-msvc | llvm-readobj --codeview - | FileCheck %s --check-prefix=OBJ

.globl _seh_fn
_seh_fn:
	.cv_fpo_proc _seh_fn 4 1
	pushl	%ebp
	.cv_fpo_pushreg %ebp
	movl	%esp, %ebp
	.cv_fpo_setframe %ebp
	subl	$16, %esp
	.cv_fpo_stackalloc 16
	.cv_fpo_endprologue
	addl	$16, %esp
	popl	%ebp
	retl
	.cv_fpo_endproc

.globl _eh_fn
_eh_fn:
	.cv_fpo_proc _eh_fn 0 2
	pushl	%ebp
	.cv_fpo_pushreg %ebp
	movl	%esp, %ebp
	.cv_fpo_setframe %ebp
	subl	$8, %esp
	.cv_fpo_stackalloc 8
	.cv_fpo_endprologue
	addl	$8, %esp
	popl	%ebp
	retl
	.cv_fpo_endproc

	.section .debug$S,"dr"
	.p2align 2
	.long 4
	.cv_fpo_data _seh_fn
	.cv_fpo_data _eh_fn
	.cv_stringtable

# ASM: .cv_fpo_proc _seh_fn 4 1
# ASM: .cv_fpo_proc _eh_fn 0 2

# OBJ:      LinkageName: _seh_fn
# OBJ:      FrameData {
# OBJ-NEXT:   RvaStart: 0x0
# OBJ:        Flags [ (0x5)
# OBJ-NEXT:     HasSEH (0x1)
# OBJ-NEXT:     IsFunctionStart (0x4)
# OBJ-NEXT:   ]
# OBJ:        RvaStart: 0x6
# OBJ-NEXT:   CodeSize: 0x5
# OBJ-NEXT:   LocalSize: 0x10
# OBJ-NEXT:   ParamsSize: 0x4
# OBJ-NEXT:   MaxStackSize: 0x0
# OBJ-NEXT:   PrologSize: 0x0
# OBJ-NEXT:   SavedRegsSize: 0x4
# OBJ-NEXT:   Flags [ (0x1)
# OBJ-NEXT:     HasSEH (0x1)
# OBJ-NEXT:   ]
# OBJ:      LinkageName: _eh_fn
# OBJ:      FrameData {
# OBJ-NEXT:   RvaStart: 0x0
# OBJ:        Flags [ (0x6)
# OBJ-NEXT:     HasEH (0x2)
# OBJ-NEXT:     IsFunctionStart (0x4)
# OBJ-NEXT:   ]
# OBJ:        RvaStart: 0x6
# OBJ-NEXT:   CodeSize: 0x5
# OBJ-NEXT:   LocalSize: 0x8
# OBJ-NEXT:   ParamsSize: 0x0
# OBJ-NEXT:   MaxStackSize: 0x0
# OBJ-NEXT:   PrologSize: 0x0
# OBJ-NEXT:   SavedRegsSize: 0x4
# OBJ-NEXT:   Flags [ (0x2)
# OBJ-NEXT:     HasEH (0x2)
# OBJ-NEXT:   ]
