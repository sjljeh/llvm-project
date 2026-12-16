; RUN: llvm-armasm -h | FileCheck %s --check-prefix=HELP32
; RUN: llvm-armasm64 -h | FileCheck %s --check-prefix=HELP64
; RUN: not llvm-armasm64 -oldit %s 2>&1 | FileCheck %s --check-prefix=ERR-ARM32-OPT
; RUN: not llvm-armasm -funcOverride:foo %s 2>&1 | FileCheck %s --check-prefix=ERR-ARM64-OPT
; RUN: not llvm-armasm64 -machine ARM %s 2>&1 | FileCheck %s --check-prefix=ERR-MACH64
; RUN: not llvm-armasm -machine ARM64 %s 2>&1 | FileCheck %s --check-prefix=ERR-MACH32
; RUN: llvm-armasm64 -nologo -filetype=asm %s | FileCheck %s --check-prefix=ASM64
; RUN: llvm-armasm64 -nologo -guard:ehcont -funcOverride:myfn -filetype=obj %s -o %t.obj
; RUN: llvm-readobj --coff-directives --symbols %t.obj | FileCheck %s --check-prefix=OBJ64
; RUN: llvm-armasm64 -nologo -machine ARM64EC -filetype=obj %s -o %t.ec.obj
; RUN: llvm-readobj --file-headers %t.ec.obj | FileCheck %s --check-prefix=EC
; RUN: llvm-armasm64 -nologo -o%t.joined.obj %s
; RUN: llvm-readobj --file-headers %t.joined.obj | FileCheck %s --check-prefix=JOINED
; RUN: not llvm-armasm64 -nologo -funcOverride: %s -o %t.bad.obj 2>&1 | FileCheck %s --check-prefix=ERR-EMPTY-FO
; RUN: not llvm-armasm64 -nologo -sourcelink:%t.does_not_exist.json %s -o %t.bad.obj 2>&1 | FileCheck %s --check-prefix=ERR-BAD-SL

; HELP32: LLVM ARM Macro Assembler
; HELP64: LLVM ARM64 Macro Assembler
; ERR-ARM32-OPT: only valid for 32-bit llvm-armasm
; ERR-ARM64-OPT: only valid for 64-bit llvm-armasm64
; ERR-MACH64: invalid -machine value 'ARM' for llvm-armasm64
; ERR-MACH32: invalid -machine value 'ARM64' for llvm-armasm

; ASM64: "@feat.00" = 16
; ASM64: nop
; ASM64: ret

; OBJ64: Name: @feat.00
; OBJ64-NEXT: Value: 16400
; OBJ64: Name: myfn_$fo_default$
; OBJ64: Name: myfn_$fo$
; OBJ64: Directive(s): /ALTERNATENAME:myfn_$fo$=myfn_$fo_default$

; EC: Machine: IMAGE_FILE_MACHINE_ARM64EC (0xA641)
; JOINED: Machine: IMAGE_FILE_MACHINE_ARM64 (0xAA64)
; ERR-EMPTY-FO: argument to '-funcOverride:' cannot be empty
; ERR-BAD-SL: cannot open sourcelink file

    nop
    ret
    END
