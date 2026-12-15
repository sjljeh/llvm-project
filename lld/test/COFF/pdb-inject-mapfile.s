# REQUIRES: x86, zstd
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.obj %s

# Verify /pdbinject:mapfile embeds /CompressedMapFile in MSVC SLPM+zstd format.
# RUN: lld-link /out:%t.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /debug /Brepro /pdb:%t.pdb /pdbinject:mapfile /mapinfo:exports %t.obj

# RUN: llvm-pdbutil dump -streams %t.pdb | FileCheck --check-prefix=STREAMS %s
# STREAMS: [Named Stream "/CompressedMapFile"]

# RUN: llvm-pdbutil export -stream='/CompressedMapFile' -out=%t.cmap %t.pdb
# RUN: od -An -tx1 -N 36 %t.cmap | FileCheck --check-prefix=MAPSTREAM %s
# MAPSTREAM: 53 4c 50 4d 01 00 00 00 01 00 00 00 20 00 00 00
# MAPSTREAM: 28 b5 2f fd

# Verify unknown /pdbinject argument fails cleanly.
# RUN: not lld-link /out:%t.bad.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /debug /pdb:%t.bad.pdb /pdbinject:unknown %t.obj 2>&1 \
# RUN:   | FileCheck --check-prefix=ERR %s
# ERR: /pdbinject: unknown option: unknown

# Verify /pdbinject:mapfile without /debug (or with /debug:none) fails cleanly.
# RUN: not lld-link /out:%t.nodebug.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /debug:none /pdbinject:mapfile %t.obj 2>&1 \
# RUN:   | FileCheck --check-prefix=NODEBUG %s
# NODEBUG: '/PDBINJECT:MAPFILE' requires '/DEBUG' specification

.text
.globl main
main:
  ret
