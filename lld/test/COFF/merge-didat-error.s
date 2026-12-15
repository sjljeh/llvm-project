# REQUIRES: x86
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t/main.s -o %t/main.obj
# RUN: llvm-lib -machine:x64 -def:%t/foo.def -out:%t/foo.lib
# RUN: not lld-link /machine:x64 /subsystem:console /entry:main /nodefaultlib \
# RUN:   /guard:cf /delayload:foo.dll /alternatename:__delayLoadHelper2=main \
# RUN:   /merge:.didat=.data /out:%t/out.exe %t/main.obj %t/foo.lib 2>&1 | FileCheck %s

# Under /GUARD:CF /DELAYLOAD /MERGE:.didat=.data, lld-link must reject
# merging .didat (matching MSVC LNK1272: cannot merge '.didat' with any section)
# instead of moving only the RO .didat descriptors into writable .data and
# leaving the RW .didat IAT split behind.

# CHECK: error:

#--- foo.def
LIBRARY foo.dll
EXPORTS
  foo_fn

#--- main.s
.text
.globl main
main:
  call foo_fn
  ret
