# REQUIRES: aarch64
# RUN: llvm-mc -triple=aarch64-windows-msvc -filetype=obj -o %t.obj %s

# Baseline without padding.
# RUN: lld-link /machine:arm64 /dll /noentry /nodefaultlib /opt:noref \
# RUN:   /export:exp1 /export:exp2 /out:%t.base.dll /map:%t.base.map %t.obj
# RUN: FileCheck --check-prefix=BASE %s < %t.base.map

# /functionpadmin:16 on ARM64 pads all functions with 16 zero bytes (even without
# CompileSym3Flags::HotPatch).
# RUN: lld-link /machine:arm64 /dll /noentry /nodefaultlib /opt:noref \
# RUN:   /functionpadmin:16 /export:exp1 /export:exp2 \
# RUN:   /out:%t.fpad.dll /map:%t.fpad.map %t.obj
# RUN: FileCheck --check-prefix=FPAD %s < %t.fpad.map
# RUN: llvm-objdump -s -j .text %t.fpad.dll | FileCheck --check-prefix=FPAD-HEX %s

# /exportpadmin:16 on ARM64 pads only exported functions, leaving internal_fn unpadded.
# RUN: lld-link /machine:arm64 /dll /noentry /nodefaultlib /opt:noref \
# RUN:   /exportpadmin:16 /export:exp1 /export:exp2 \
# RUN:   /out:%t.epad.dll /map:%t.epad.map %t.obj
# RUN: FileCheck --check-prefix=EPAD %s < %t.epad.map

# Bare /exportpadmin and :0 error on ARM64.
# RUN: not lld-link /machine:arm64 /dll /noentry /nodefaultlib /exportpadmin \
# RUN:   /out:%t.err.dll %t.obj 2>&1 | FileCheck --check-prefix=ERR %s
# RUN: not lld-link /machine:arm64 /dll /noentry /nodefaultlib /exportpadmin:0 \
# RUN:   /out:%t.err0.dll %t.obj 2>&1 | FileCheck --check-prefix=ERR %s
# RUN: not lld-link /machine:arm64 /dll /noentry /nodefaultlib /functionpadmin:0 \
# RUN:   /out:%t.ferr0.dll %t.obj 2>&1 | FileCheck --check-prefix=FERR %s

# Unaligned padding values (/functionpadmin:5, /exportpadmin:5) still keep ARM64
# entry points 4-byte aligned even when input sections have 1-byte alignment.
# RUN: lld-link /machine:arm64 /dll /noentry /nodefaultlib /opt:noref \
# RUN:   /functionpadmin:5 /export:exp1 /export:exp2 /export:unaligned_fn \
# RUN:   /out:%t.fpad5.dll /map:%t.fpad5.map %t.obj
# RUN: FileCheck --check-prefix=FPAD5 %s < %t.fpad5.map

# BASE: 0001:00000000       exp1
# BASE: 0001:00000004       exp2
# BASE: 0001:00000008       internal_fn

# FPAD: 0001:00000010       exp1
# FPAD: 0001:00000024       exp2
# FPAD: 0001:00000038       internal_fn

# FPAD-HEX: Contents of section .text:
# FPAD-HEX-NEXT: 180001000 00000000 00000000 00000000 00000000
# FPAD-HEX-NEXT: 180001010 c0035fd6 00000000 00000000 00000000

# EPAD: 0001:00000010       exp1
# EPAD: 0001:00000024       exp2
# EPAD: 0001:00000028       internal_fn

# ERR: error: /exportpadmin: invalid argument for this machine:
# FERR: error: /functionpadmin: invalid argument for this machine: 0

# FPAD5: 0001:00000008       exp1
# FPAD5: 0001:00000014       exp2
# FPAD5: 0001:00000020       internal_fn
# FPAD5: 0001:0000002c       unaligned_fn

.section .text$a,"xr"
.globl exp1
.p2align 2
exp1:
  ret

.section .text$b,"xr"
.globl exp2
.p2align 2
exp2:
  ret

.section .text$c,"xr"
.globl internal_fn
.p2align 2
internal_fn:
  ret

.section .text$d,"xr"
.globl unaligned_fn
unaligned_fn:
  ret
