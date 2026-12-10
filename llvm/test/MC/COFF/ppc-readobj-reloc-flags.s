# REQUIRES: powerpc-registered-target
# Verify llvm-readobj decodes and prints PowerPC COFF relocation modifier flags
# (IMAGE_REL_PPC_BRTAKEN, IMAGE_REL_PPC_BRNTAKEN, etc.) in both compact and
# expanded relocation output.

# RUN: llvm-mc -triple=powerpcle-pc-windows -filetype=obj %s -o %t.obj
# RUN: llvm-readobj --relocations %t.obj | FileCheck %s --check-prefix=COMPACT
# RUN: llvm-readobj --relocations --expand-relocs %t.obj | FileCheck %s --check-prefix=EXPAND

	.extern ext_fn
	.text
	beq+ ext_fn
	beq- ext_fn
	bl ext_fn

# COMPACT:      Section ({{[0-9]+}}) .text {
# COMPACT-NEXT:   0x0 IMAGE_REL_PPC_REL14|BRTAKEN ext_fn
# COMPACT-NEXT:   0x4 IMAGE_REL_PPC_REL14|BRNTAKEN ext_fn
# COMPACT-NEXT:   0x8 IMAGE_REL_PPC_REL24 ext_fn
# COMPACT-NEXT: }

# EXPAND:      Section ({{[0-9]+}}) .text {
# EXPAND-NEXT:   Relocation {
# EXPAND-NEXT:     Offset: 0x0
# EXPAND-NEXT:     Type: IMAGE_REL_PPC_REL14 (519)
# EXPAND-NEXT:     Symbol: ext_fn
# EXPAND-NEXT:     SymbolIndex: {{[0-9]+}}
# EXPAND-NEXT:     Flags [ (0x200)
# EXPAND-NEXT:       IMAGE_REL_PPC_BRTAKEN (0x200)
# EXPAND-NEXT:     ]
# EXPAND-NEXT:   }
# EXPAND-NEXT:   Relocation {
# EXPAND-NEXT:     Offset: 0x4
# EXPAND-NEXT:     Type: IMAGE_REL_PPC_REL14 (1031)
# EXPAND-NEXT:     Symbol: ext_fn
# EXPAND-NEXT:     SymbolIndex: {{[0-9]+}}
# EXPAND-NEXT:     Flags [ (0x400)
# EXPAND-NEXT:       IMAGE_REL_PPC_BRNTAKEN (0x400)
# EXPAND-NEXT:     ]
# EXPAND-NEXT:   }
# EXPAND-NEXT:   Relocation {
# EXPAND-NEXT:     Offset: 0x8
# EXPAND-NEXT:     Type: IMAGE_REL_PPC_REL24 (6)
# EXPAND-NEXT:     Symbol: ext_fn
# EXPAND-NEXT:     SymbolIndex: {{[0-9]+}}
# EXPAND-NEXT:   }
# EXPAND-NEXT: }
