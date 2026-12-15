# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o main.obj main.s

# Verify /sourcelink embeds sourcelink$1 (JSON) and empty sourcelink$2.
# RUN: lld-link /out:app.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /debug /Brepro /pdb:app.pdb /sourcelink:sl.json main.obj

# RUN: llvm-pdbutil export -stream='sourcelink$1' -out=- app.pdb | FileCheck --check-prefix=SL1 %s
# SL1: {"documents":{"*":"https://example.invalid/*"}}

# RUN: llvm-pdbutil dump -streams app.pdb | FileCheck --check-prefix=STREAMS %s
# STREAMS-DAG: [Named Stream "sourcelink$1"]
# STREAMS-DAG: ({{ *}}0 bytes): [Named Stream "sourcelink$2"]

# Verify missing /sourcelink file produces an error.
# RUN: not lld-link /out:bad.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /debug /pdb:bad.pdb /sourcelink:nonexistent.json main.obj 2>&1 \
# RUN:   | FileCheck --check-prefix=ERR %s
# ERR: /sourcelink: could not open 'nonexistent.json'

# Verify empty /sourcelink file produces an error (LNK1136).
# RUN: touch empty.json
# RUN: not lld-link /out:empty.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /debug /pdb:empty.pdb /sourcelink:empty.json main.obj 2>&1 \
# RUN:   | FileCheck --check-prefix=EMPTY %s
# EMPTY: /sourcelink: invalid or corrupt file 'empty.json' (empty)

#--- main.s
.text
.globl main
main:
  ret

#--- sl.json
{"documents":{"*":"https://example.invalid/*"}}
