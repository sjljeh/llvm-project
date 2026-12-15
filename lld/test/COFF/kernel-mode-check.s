# REQUIRES: x86
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc %t.dir/kernel.s -filetype=obj -o %t.dir/kernel.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc %t.dir/nonkernel.s -filetype=obj -o %t.dir/nonkernel.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc %t.dir/rsrc.s -filetype=obj -o %t.dir/rsrc.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc %t.dir/loadcfg.s -filetype=obj -o %t.dir/loadcfg.obj
# RUN: llvm-lib /machine:x64 /out:%t.dir/fakecrt.lib %t.dir/loadcfg.obj
# RUN: llvm-lib /machine:x64 /def:%t.dir/ntos.def /out:%t.dir/ntos.lib

# 1. Object compiled with /kernel (Feat00Flags::Kernel = 0x40000000) plus .rsrc,
#    import library, and a lazy CRT archive defining _load_config_used links
#    cleanly under /KERNEL /WX with zero warnings (matching link.exe).
# RUN: lld-link /driver /kernel /WX /subsystem:native /entry:DriverEntry /nodefaultlib \
# RUN:   /out:%t.dir/ok.sys %t.dir/kernel.obj %t.dir/rsrc.obj %t.dir/ntos.lib %t.dir/fakecrt.lib 2>&1 | count 0

# 1b. Explicitly pulling the non-kernel loadcfg.obj via /include:_load_config_used warns LNK4257.
# RUN: lld-link /driver /kernel /subsystem:native /entry:DriverEntry /nodefaultlib \
# RUN:   /include:_load_config_used /out:%t.dir/inc.sys %t.dir/kernel.obj %t.dir/ntos.lib %t.dir/fakecrt.lib 2>&1 \
# RUN:   | FileCheck --check-prefix=WARN-CRT %s
# WARN-CRT: warning: {{.*}}loadcfg.obj): object file was not compiled for kernel mode; the image might not run [LNK4257]

# 2. Object lacking Feat00Flags::Kernel warns LNK4257 under /KERNEL (exit 0 without /WX).
# RUN: lld-link /driver /kernel /subsystem:native /entry:DriverEntry /nodefaultlib \
# RUN:   /out:%t.dir/warn.sys %t.dir/nonkernel.obj 2>&1 | FileCheck --check-prefix=WARN %s
# WARN: warning: {{.*}}nonkernel.obj: object file was not compiled for kernel mode; the image might not run [LNK4257]

# 3. Under /KERNEL /WX, LNK4257 fails the link as an error.
# RUN: not lld-link /driver /kernel /WX /subsystem:native /entry:DriverEntry /nodefaultlib \
# RUN:   /out:%t.dir/err.sys %t.dir/nonkernel.obj 2>&1 | FileCheck --check-prefix=ERR %s
# ERR: error: {{.*}}nonkernel.obj: object file was not compiled for kernel mode; the image might not run [LNK4257]

# 4. /ignore:4257 suppresses the warning even under /WX.
# RUN: lld-link /driver /kernel /WX /ignore:4257 /subsystem:native /entry:DriverEntry /nodefaultlib \
# RUN:   /out:%t.dir/ign.sys %t.dir/nonkernel.obj 2>&1 | count 0

#--- kernel.s
        .def @feat.00; .scl 3; .type 0; .endef
        .globl @feat.00
@feat.00 = 0x40000100

        .text
        .globl DriverEntry
DriverEntry:
        callq *__imp_DbgPrint(%rip)
        xorl %eax, %eax
        retq

#--- nonkernel.s
        .def @feat.00; .scl 3; .type 0; .endef
        .globl @feat.00
@feat.00 = 0x00000100

        .text
        .globl DriverEntry
DriverEntry:
        xorl %eax, %eax
        retq

#--- rsrc.s
        .section .rsrc$01,"dr"
        .long 0, 0, 0, 0

#--- loadcfg.s
        .def @feat.00; .scl 3; .type 0; .endef
        .globl @feat.00
@feat.00 = 0x00000100

        .section .rdata,"dr"
        .p2align 3
        .globl _load_config_used
_load_config_used:
        .long 256
        .space 252

#--- ntos.def
LIBRARY ntoskrnl.exe
EXPORTS
  DbgPrint
