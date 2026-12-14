# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o main.obj main.s

# Test /sourcelink, /pdbinject:mapfile, /pdb4gbstreams, /fastfail:no, /base:@file,key,
# and VS18 14.52/14.53 build flags.
# RUN: lld-link /out:app.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /debug /pdb:app.pdb /pdb4gbstreams \
# RUN:   /sourcelink:sl.json /pdbinject:mapfile /map \
# RUN:   /fastfail /fastfail:no \
# RUN:   /base:@bases.txt,MyApp \
# RUN:   /linkreprotarget:app.exe \
# RUN:   /dynamicdeopt /dynamicdeopt:sync /dynamicdeopt:suffix=.deopt /dynamicdeopt-allowicf \
# RUN:   /spd:app.spd /spdembed /spdin:app.spd /spgo \
# RUN:   /genprofile /fastgenprofile /useprofile \
# RUN:   main.obj

# Verify /base:@bases.txt,MyApp set ImageBase to 0x240000000.
# RUN: llvm-readobj --file-headers app.exe | FileCheck --check-prefix=BASE %s
# BASE: ImageBase: 0x240000000

# Verify /sourcelink embedded sourcelink$1 (JSON) and empty sourcelink$2.
# RUN: llvm-pdbutil export -stream='sourcelink$1' -out=- app.pdb | FileCheck --check-prefix=SL1 %s
# SL1: {"documents":{"*":"https://example.invalid/*"}}

# RUN: llvm-pdbutil dump -streams app.pdb | FileCheck --check-prefix=STREAMS %s
# STREAMS-DAG: [Named Stream "sourcelink$1"]
# STREAMS-DAG: ({{ *}}0 bytes): [Named Stream "sourcelink$2"]
# STREAMS-DAG: [Named Stream "/CompressedMapFile"]

# Verify /CompressedMapFile uses MSVC's SLPM + zstd container format.
# RUN: llvm-pdbutil export -stream='/CompressedMapFile' -out=cmap.bin app.pdb
# RUN: od -An -tx1 -N 36 cmap.bin | FileCheck --check-prefix=MAPSTREAM %s
# MAPSTREAM: 53 4c 50 4d 01 00 00 00 01 00 00 00 20 00 00 00
# MAPSTREAM: 28 b5 2f fd

# Verify missing key in /base:@file,key warns LNK4198 and uses default base.
# RUN: lld-link /out:bad.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /base:@bases.txt,NoSuchKey main.obj 2>&1 | FileCheck --check-prefix=BADKEY %s
# RUN: llvm-readobj --file-headers bad.exe | FileCheck --check-prefix=DEFBASE %s
# BADKEY: /base: key 'NoSuchKey' not found in bases.txt; using default base address [LNK4198]
# DEFBASE: ImageBase: 0x140000000

#--- main.s
.text
.globl main
main:
  ret

#--- sl.json
{"documents":{"*":"https://example.invalid/*"}}

#--- bases.txt
; Base address table
other   0x180000000 0x00010000
myapp   0x240000000 0x00020000
