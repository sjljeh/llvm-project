# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.obj %s

# Default: volatile metadata is emitted and __volatile_metadata points to it.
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

# ENABLED:  VolatileMetadataPointer: 0x14000{{[1-9A-Fa-f][0-9A-Fa-f]*}}
# DISABLED: VolatileMetadataPointer: 0x0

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
