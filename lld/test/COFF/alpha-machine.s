# RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %s -o %t.alpha64.obj
# RUN: lld-link /machine:alpha64 /entry:start /subsystem:native /nodefaultlib %t.alpha64.obj /out:%t.alpha64.exe
# RUN: llvm-readobj --file-headers %t.alpha64.exe | FileCheck %s --check-prefix=ALPHA64
# RUN: llvm-mc -triple=alpha-pc-windows-msvc -filetype=obj %s -o %t.alpha32.obj
# RUN: lld-link /machine:alpha /entry:start /subsystem:native /nodefaultlib %t.alpha32.obj /out:%t.alpha32.exe
# RUN: llvm-readobj --file-headers %t.alpha32.exe | FileCheck %s --check-prefix=ALPHA32
# RUN: not lld-link /machine:alpha /entry:start /subsystem:native /nodefaultlib %t.alpha64.obj /out:%t.bad1.exe 2>&1 | FileCheck %s --check-prefix=MISMATCH32
# RUN: not lld-link /machine:x64 /entry:start /subsystem:native /nodefaultlib %t.alpha64.obj /out:%t.bad2.exe 2>&1 | FileCheck %s --check-prefix=INCOMPAT

.text
.globl start
start:
  ret

# ALPHA64: Format: COFF-Alpha64
# ALPHA64: Machine: IMAGE_FILE_MACHINE_ALPHA64 (0x284)
# ALPHA64: Magic: 0x20B
# ALPHA64: ImageBase: 0x140000000
# ALPHA64: Subsystem: IMAGE_SUBSYSTEM_NATIVE (0x1)

# ALPHA32: Format: COFF-Alpha
# ALPHA32: Machine: IMAGE_FILE_MACHINE_ALPHA (0x184)
# ALPHA32: Magic: 0x10B
# ALPHA32: ImageBase: 0x400000
# ALPHA32: SectionAlignment: 8192
# ALPHA32: Subsystem: IMAGE_SUBSYSTEM_NATIVE (0x1)

# MISMATCH32: machine type alpha64 conflicts with alpha
# INCOMPAT: machine type alpha64 conflicts with x64
