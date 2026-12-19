# REQUIRES: x86, arm
# RUN: rm -rf %t && split-file %s %t

# --- /map with DefinedAbsolute entry (explicit absolute or /force:unresolved) ---
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t/abs-entry.s -o %t/abs-entry.obj
# RUN: lld-link /subsystem:console /entry:abs_entry /map:%t/abs.map /out:%t/abs.exe %t/abs-entry.obj
# RUN: FileCheck %s --check-prefix=MAP-ABS < %t/abs.map
# MAP-ABS: entry point at         0000:00001000

# RUN: lld-link /subsystem:console /entry:missing_entry /force:unresolved /map:%t/miss.map /out:%t/miss.exe %t/abs-entry.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=WARN-MISS
# WARN-MISS: warning: {{.*}}undefined symbol: missing_entry
# RUN: FileCheck %s --check-prefix=MAP-MISS < %t/miss.map
# MAP-MISS: entry point at         0000:00000000

# --- .tls$ + unresolved _tls_used under /force:unresolved ---
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t/tls-abs.s -o %t/tls-abs.obj
# RUN: lld-link /subsystem:console /entry:main /force:unresolved /out:%t/tls.exe %t/tls-abs.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=WARN-TLS
# WARN-TLS: warning: {{.*}}undefined symbol: _tls_used

# --- ARMNT /force:unresolved vs genuine absolute symbol ---
# RUN: llvm-mc -triple=thumbv7-windows-msvc -filetype=obj %t/arm-force.s -o %t/arm-force.obj
# RUN: lld-link /subsystem:console /entry:main /force:unresolved /out:%t/arm.exe %t/arm-force.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=WARN-ARM
# WARN-ARM: warning: {{.*}}undefined symbol: missing_arm_fn

# RUN: llvm-mc -triple=thumbv7-windows-msvc -filetype=obj %t/arm-abs.s -o %t/arm-abs.obj
# RUN: llvm-mc -triple=thumbv7-windows-msvc -filetype=obj %t/arm-abs-def.s -o %t/arm-abs-def.obj
# RUN: not lld-link /subsystem:console /entry:main /force:unresolved /out:%t/arm-abs.exe %t/arm-abs.obj %t/arm-abs-def.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ERR-ARM-ABS
# ERR-ARM-ABS: error: {{.*}}arm-abs.obj: absolute symbol 'user_abs' cannot be the target of an IMAGE_REL_ARM_BRANCH24T relocation

# --- /safeseh + /force:unresolved vs genuine absolute .safeseh handler ---
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t/safeseh-force.s -o %t/safeseh-force.obj
# RUN: lld-link /subsystem:console /entry:main /safeseh /force:unresolved /out:%t/seh.exe %t/safeseh-force.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=WARN-SEH
# WARN-SEH: warning: {{.*}}undefined symbol: _missing_handler

# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t/safeseh-abs.s -o %t/safeseh-abs.obj
# RUN: not lld-link /subsystem:console /entry:main /safeseh /force:unresolved /out:%t/seh-abs.exe %t/safeseh-abs.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ERR-SEH-ABS
# ERR-SEH-ABS: error: LNK1279: invalid or corrupt file: {{.*}}safeseh-abs.obj contains invalid .sxdata contributions ('_abs_handler')

#--- abs-entry.s
.globl abs_entry
abs_entry = 0x1000
.text
.globl helper
helper:
  ret

#--- tls-abs.s
.section .tls$,"drw"
  .long 1
.text
.globl main
main:
  lea _tls_used(%rip), %rax
  ret

#--- arm-force.s
.syntax unified
.thumb
.text
.globl main
.thumb_func
main:
  bl missing_arm_fn
  b.w missing_arm_fn
  beq.w missing_arm_fn
  bx lr
.section .rdata,"dr"
  .rva missing_arm_fn

#--- arm-abs.s
.syntax unified
.thumb
.text
.globl main
.thumb_func
main:
  bl user_abs
  bx lr

#--- arm-abs-def.s
.globl user_abs
user_abs = 0x1000

#--- safeseh-force.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 1
.text
.globl _main
_main:
  ret
.safeseh _missing_handler

#--- safeseh-abs.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 1
.globl _abs_handler
_abs_handler = 0x1000
.text
.globl _main
_main:
  ret
.safeseh _abs_handler
