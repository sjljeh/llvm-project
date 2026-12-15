# REQUIRES: x86

# Verify that IMPORT_NAME_NOPREFIX and IMPORT_NAME_UNDECORATE only strip a
# leading underscore on x86 (I386), preserving leading underscores on x64.

# RUN: split-file %s %t.dir
# RUN: %python %t.dir/mkimp.py 0x8664 %t.dir/x64_noprefix.obj _foo 2
# RUN: %python %t.dir/mkimp.py 0x8664 %t.dir/x64_undec.obj _bar@4 3
# RUN: llvm-lib /out:%t.dir/x64.lib %t.dir/x64_noprefix.obj %t.dir/x64_undec.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/x64.s -o %t.dir/x64.obj
# RUN: lld-link /out:%t.dir/x64.exe /entry:main /subsystem:console \
# RUN:   %t.dir/x64.obj %t.dir/x64.lib
# RUN: llvm-readobj --coff-imports %t.dir/x64.exe | FileCheck --check-prefix=X64 %s

# X64:      Import {
# X64-NEXT:   Name: test.dll
# X64:        Symbol: _bar (0)
# X64-NEXT:   Symbol: _foo (0)

# RUN: %python %t.dir/mkimp.py 0x014c %t.dir/x86_noprefix.obj _foo 2
# RUN: %python %t.dir/mkimp.py 0x014c %t.dir/x86_undec.obj _bar@4 3
# RUN: llvm-lib /out:%t.dir/x86.lib %t.dir/x86_noprefix.obj %t.dir/x86_undec.obj
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t.dir/x86.s -o %t.dir/x86.obj
# RUN: lld-link /out:%t.dir/x86.exe /entry:main /subsystem:console /safeseh:no \
# RUN:   %t.dir/x86.obj %t.dir/x86.lib
# RUN: llvm-readobj --coff-imports %t.dir/x86.exe | FileCheck --check-prefix=X86 %s

# X86:      Import {
# X86-NEXT:   Name: test.dll
# X86:        Symbol: bar (0)
# X86-NEXT:   Symbol: foo (0)

#--- mkimp.py
import struct, sys
machine = int(sys.argv[1], 0)
outpath = sys.argv[2]
sym = sys.argv[3].encode('ascii') + b'\0'
name_type = int(sys.argv[4])
dll = b'test.dll\0'
payload = sym + dll
# coff_import_header: Sig1=0, Sig2=0xFFFF, Version=0, Machine, TimeDateStamp=0,
# SizeOfData, OrdinalHint=0, TypeInfo=(name_type << 2) | IMPORT_CODE(0)
hdr = struct.pack('<HHHHIIHH', 0, 0xFFFF, 0, machine, 0, len(payload), 0, name_type << 2)
with open(outpath, 'wb') as f:
    f.write(hdr + payload)

#--- x64.s
.text
.globl main
main:
  call _foo
  call "_bar@4"
  ret

#--- x86.s
.text
.globl _main
_main:
  call _foo
  call "_bar@4"
  ret
