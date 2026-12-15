# REQUIRES: x86
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-lib -machine:x64 -def:%t/a.def -out:%t/a.lib
# RUN: llvm-lib -machine:x64 -def:%t/b.def -out:%t/b.lib
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t/main.s -o %t/main.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t/didat.s -o %t/didat.obj

# --- Two delay-loaded DLLs exporting same external name `foo`, plus
#             a user symbol named `__imp___load_foo` under /guard:cf ---
# RUN: lld-link /subsystem:console /entry:main /nodefaultlib /guard:cf \
# RUN:   /delayload:a.dll /delayload:b.dll /alternatename:__delayLoadHelper2=main \
# RUN:   /out:%t/both.exe %t/main.obj %t/a.lib %t/b.lib
# RUN: llvm-readobj --coff-load-config --coff-imports %t/both.exe | FileCheck %s --check-prefix=BOTH

# BOTH:      DelayImport {
# BOTH-NEXT:   Name: a.dll
# BOTH:      DelayImport {
# BOTH-NEXT:   Name: b.dll
# BOTH:      GuardCFFunctionCount: 3
# BOTH:      GuardAddressTakenIatEntryCount: 2

# --- Input writable .didat + /guard:cf + /delayload emits ONE .didat ---
# RUN: lld-link /subsystem:console /entry:main /nodefaultlib /guard:cf \
# RUN:   /delayload:a.dll /alternatename:__delayLoadHelper2=main \
# RUN:   /out:%t/didat.exe %t/didat.obj %t/a.lib
# RUN: llvm-readobj --sections %t/didat.exe | FileCheck %s --check-prefix=SINGLE-DIDAT

# SINGLE-DIDAT:     Name: .didat
# SINGLE-DIDAT-NOT: Name: .didat

#--- a.def
LIBRARY a.dll
EXPORTS
  foo_a = foo

#--- b.def
LIBRARY b.dll
EXPORTS
  foo_b = foo

#--- main.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 0x800

.text
.def main; .scl 2; .type 32; .endef
.globl main
main:
  lea __imp_foo_a(%rip), %rax
  lea __imp_foo_b(%rip), %rcx
  lea __imp___load_foo(%rip), %rdx
  ret

.data
.globl __imp___load_foo
__imp___load_foo:
  .quad 0x1234

.section .giats$y,"dr"
  .symidx __imp_foo_a
  .symidx __imp_foo_b

.section .rdata,"dr"
.p2align 3
.globl _load_config_used
_load_config_used:
  .long 256
  .fill 124, 1, 0
  .quad __guard_fids_table
  .quad __guard_fids_count
  .long __guard_flags
  .long 0
  .quad 0
  .quad __guard_iat_table
  .quad __guard_iat_count
  .quad __guard_longjmp_table
  .quad __guard_longjmp_count
  .fill 64, 1, 0

#--- didat.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 0x800

.text
.def main; .scl 2; .type 32; .endef
.globl main
main:
  call foo_a
  lea custom_didat(%rip), %rax
  ret

.section .didat,"drw"
.globl custom_didat
custom_didat:
  .quad 0xdeadbeef
