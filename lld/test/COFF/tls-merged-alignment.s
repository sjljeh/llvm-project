# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir

# Verify that when .tls is merged into another section via /merge:.tls=<dest>,
# the start of the TLS template is aligned to the maximum alignment across
# all .tls/.tls$* contributions, and template-relative (SECREL) offsets
# preserve each thread_local variable's alignment even when preceding data in
# the destination section ends at an unaligned offset.

# RUN: llvm-mc -filetype=obj -triple=x86_64-windows-msvc x64.s -o x64.obj
# RUN: lld-link /entry:main /nodefaultlib /merge:.tls=.rdata /out:x64.exe x64.obj
# RUN: llvm-readobj --coff-tls-directory --hex-dump=.data x64.exe | FileCheck %s --check-prefix=X64

# X64:      Hex dump of section '.data':
# X64-NEXT: 0x{{[0-9a-f]+}} 10000000 40000000
# X64:      TLSDirectory {
# X64-NEXT:   StartAddressOfRawData: 0x14000{{[0-9A-F]+[048C]0}}
# X64:        Characteristics [ (0x700000)
# X64-NEXT:     IMAGE_SCN_ALIGN_64BYTES (0x700000)

# RUN: llvm-mc -filetype=obj -triple=i686-windows-msvc x86.s -o x86.obj
# RUN: lld-link /safeseh:no /entry:main /nodefaultlib /merge:.tls=.rdata /out:x86.exe x86.obj
# RUN: llvm-readobj --coff-tls-directory --hex-dump=.data x86.exe | FileCheck %s --check-prefix=X86

# X86:      Hex dump of section '.data':
# X86-NEXT: 0x{{[0-9a-f]+}} 10000000 40000000
# X86:      TLSDirectory {
# X86-NEXT:   StartAddressOfRawData: 0x40{{[0-9A-F]+[048C]0}}
# X86:        Characteristics [ (0x700000)
# X86-NEXT:     IMAGE_SCN_ALIGN_64BYTES (0x700000)

# Explicit /merge:.tls=.data and /lldmingw /merge:.tls=.rdata must also align
# the template and rebase SECREL.
# RUN: lld-link /entry:main /nodefaultlib /merge:.tls=.data /out:x64-data.exe x64.obj 2>&1 | FileCheck %s --allow-empty --check-prefix=NOWARN
# RUN: llvm-readobj --coff-tls-directory --hex-dump=.data x64-data.exe | FileCheck %s --check-prefix=X64
# RUN: lld-link /lldmingw /entry:main /nodefaultlib /merge:.tls=.rdata /out:x64-mingw.exe x64.obj
# RUN: llvm-readobj --coff-tls-directory --hex-dump=.data x64-mingw.exe | FileCheck %s --check-prefix=X64

# Non-MinGW default merges .tls into .rdata automatically without /merge:.
# RUN: lld-link /entry:main /nodefaultlib /out:x64-default.exe x64.obj
# RUN: llvm-readobj --sections x64-default.exe | FileCheck %s --check-prefix=DEF-MERGED
# RUN: llvm-readobj --coff-tls-directory --hex-dump=.data x64-default.exe | FileCheck %s --check-prefix=X64
# DEF-MERGED-NOT: Name: .tls
# DEF-MERGED: Name: .rdata
# DEF-MERGED: Characteristics [ (0x40000040)

# MinGW keeps .tls separate by default.
# RUN: lld-link /lldmingw /entry:main /nodefaultlib /out:x64-mingw-def.exe x64.obj
# RUN: llvm-readobj --sections x64-mingw-def.exe | FileCheck %s --check-prefix=MINGW-SEP
# MINGW-SEP: Name: .tls

# NOWARN-NOT: warning:

#--- x64.s
        .text
        .globl main
main:
        movl _tls_index(%rip), %eax
        retq

        # Unaligned .rdata content preceding the merged .tls template.
        .section .rdata,"dr"
        .byte 1, 2, 3, 4, 5
        .globl _tls_used
        .p2align 3
_tls_used:
        .quad _tls_start
        .quad _tls_end
        .quad _tls_index
        .quad 0
        .long 0
        .long 0

        .section .tls,"dw"
        .globl _tls_start
_tls_start:
        .byte 0

        .section .tls$A,"dw"
        .p2align 4
        .globl tls16
tls16:
        .long 1

        .section .tls$B,"dw"
        .p2align 6
        .globl tls64
tls64:
        .long 2

        .section .tls$ZZZ,"dw"
        .globl _tls_end
_tls_end:
        .byte 0

        .data
        .globl secrel_table
secrel_table:
        .secrel32 tls16
        .secrel32 tls64
        .globl _tls_index
_tls_index:
        .long 0

#--- x86.s
        .text
        .globl _main
_main:
        movl __tls_index, %eax
        retl

        # Unaligned .rdata content preceding the merged .tls template.
        .section .rdata,"dr"
        .byte 1, 2, 3, 4, 5
        .globl __tls_used
        .p2align 2
__tls_used:
        .long __tls_start
        .long __tls_end
        .long __tls_index
        .long 0
        .long 0
        .long 0

        .section .tls,"dw"
        .globl __tls_start
__tls_start:
        .byte 0

        .section .tls$A,"dw"
        .p2align 4
        .globl _tls16
_tls16:
        .long 1

        .section .tls$B,"dw"
        .p2align 6
        .globl _tls64
_tls64:
        .long 2

        .section .tls$ZZZ,"dw"
        .globl __tls_end
__tls_end:
        .byte 0

        .data
        .globl _secrel_table
_secrel_table:
        .secrel32 _tls16
        .secrel32 _tls64
        .globl __tls_index
__tls_index:
        .long 0
