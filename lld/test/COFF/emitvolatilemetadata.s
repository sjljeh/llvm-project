# REQUIRES: x86
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.obj %t.dir/with_lc.s
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.min.obj %t.dir/minimal.s

# Default: when __volatile_metadata is referenced, volatile metadata is emitted.
# RUN: lld-link /out:%t.default.exe /entry:main /subsystem:console /nodefaultlib %t.obj
# RUN: llvm-readobj --coff-load-config %t.default.exe | FileCheck --check-prefix=ENABLED %s

# Explicit /emitvolatilemetadata.
# RUN: lld-link /out:%t.on.exe /entry:main /subsystem:console /nodefaultlib /emitvolatilemetadata %t.obj
# RUN: llvm-readobj --coff-load-config %t.on.exe | FileCheck --check-prefix=ENABLED %s

# Explicit /emitvolatilemetadata:no clears VolatileMetadataPointer to 0x0.
# RUN: lld-link /out:%t.off.exe /entry:main /subsystem:console /nodefaultlib /emitvolatilemetadata:no %t.obj
# RUN: llvm-readobj --coff-load-config %t.off.exe | FileCheck --check-prefix=DISABLED %s

# Legacy alias /volatilemetadata[:no] interoperates with /emitvolatilemetadata[:no] (last flag wins).
# RUN: lld-link /out:%t.alias1.exe /entry:main /subsystem:console /nodefaultlib /volatilemetadata:no /emitvolatilemetadata %t.obj
# RUN: llvm-readobj --coff-load-config %t.alias1.exe | FileCheck --check-prefix=ENABLED %s
# RUN: lld-link /out:%t.alias2.exe /entry:main /subsystem:console /nodefaultlib /emitvolatilemetadata /volatilemetadata:no %t.obj
# RUN: llvm-readobj --coff-load-config %t.alias2.exe | FileCheck --check-prefix=DISABLED %s

# Minimal .text-only object without __volatile_metadata or .voltbl/@vol.md does
# not synthesize .rdata unless /emitvolatilemetadata is explicitly requested.
# RUN: lld-link /out:%t.min.exe /entry:main /subsystem:console /nodefaultlib %t.min.obj
# RUN: llvm-readobj --sections %t.min.exe | FileCheck --check-prefix=NO-RDATA %s
# RUN: lld-link /out:%t.min-on.exe /entry:main /subsystem:console /nodefaultlib /emitvolatilemetadata %t.min.obj
# RUN: llvm-readobj --sections %t.min-on.exe | FileCheck --check-prefix=HAS-RDATA %s

# ENABLED:   VolatileMetadataPointer: 0x14000{{[1-9A-Fa-f][0-9A-Fa-f]*}}
# DISABLED:  VolatileMetadataPointer: 0x0
# NO-RDATA-NOT: Name: .rdata
# HAS-RDATA: Name: .rdata

#--- with_lc.s
.text
.globl main
main:
  ret

.section .rdata,"dr"
.globl _load_config_used
.p2align 3
_load_config_used:
  .long 0x140
  .fill 0xfc, 1, 0
  .quad __volatile_metadata
  .fill 0x38, 1, 0

#--- minimal.s
.text
.globl main
main:
  ret
