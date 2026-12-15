# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj

# Verify additional no-op MSVC link.exe compatibility flags and /comment: in
# .drectve are accepted cleanly without LNK4044 warnings (even under /WX).
# RUN: lld-link /wx /out:%t.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /d2:-FH4- /fastfail /fastfail:no /pdb4gbstreams \
# RUN:   /linkreprotarget:foo.exe /dynamicdeopt /dynamicdeopt:sync \
# RUN:   /dynamicdeopt-allowicf /spd:out.spd /spdembed /spdin:in.spd \
# RUN:   /spgo /spgo:opt /genprofile /genprofile:pgd=a.pgd \
# RUN:   /fastgenprofile /fastgenprofile:pgd=a.pgd \
# RUN:   /useprofile /useprofile:pgd=a.pgd /noassembly \
# RUN:   /delaysign /delaysign:no /keyfile:k.snk /keycontainer:kc \
# RUN:   /clrimagetype:ijw /clrloaderoptimization:md \
# RUN:   /clrsupportlasterror /clrsupportlasterror:no \
# RUN:   /clrthreadattribute:mta /clrunmanagedcodecheck /clrunmanagedcodecheck:no \
# RUN:   /assemblylinkresource:a.res /assemblymodule:a.netmodule \
# RUN:   /assemblyresource:b.res %t.obj

.text
.globl main
main:
  ret

.section .drectve,"yn"
  .ascii " /comment:\"compiler-metadata\" "
