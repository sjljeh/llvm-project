# REQUIRES: x86
# RUN: rm -rf %t.dir && split-file %s %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/dll.s -o %t.dir/dll.obj

# 1. UTF-8 BOM + DESCRIPTION (warning, not error) + SECTIONS directive.
# RUN: %python %t.dir/mkdefs.py %t.dir
# RUN: lld-link /dll /noentry /out:%t.dir/utf8.dll /def:%t.dir/utf8.def %t.dir/dll.obj 2>&1 | FileCheck %s --check-prefix=DESCWARN
# RUN: llvm-readobj --sections --coff-exports %t.dir/utf8.dll | FileCheck %s --check-prefix=UTF8

# DESCWARN: warning: DESCRIPTION statement not supported for the target platform; ignored [LNK4017]
# UTF8:     Name: .mysec
# UTF8:     Characteristics [
# UTF8-NEXT:  IMAGE_SCN_CNT_INITIALIZED_DATA
# UTF8-NEXT:  IMAGE_SCN_MEM_READ
# UTF8-NEXT:  IMAGE_SCN_MEM_SHARED
# UTF8-NEXT:  IMAGE_SCN_MEM_WRITE
# UTF8-NEXT:]
# UTF8:     Export {
# UTF8-NEXT:  Ordinal: 1
# UTF8-NEXT:  Name: fn_a

# 2. UTF-16 LE BOM .def file.
# RUN: lld-link /dll /noentry /out:%t.dir/utf16.dll /def:%t.dir/utf16.def %t.dir/dll.obj
# RUN: llvm-readobj --coff-exports %t.dir/utf16.dll | FileCheck %s --check-prefix=UTF16

# UTF16:     Export {
# UTF16-NEXT:  Ordinal: 3
# UTF16-NEXT:  Name: fn_a

# 3. /DEF: wins over /EXPORT: regardless of argument order.
# RUN: lld-link /dll /noentry /out:%t.dir/prec1.dll /export:fn_a,@2 /def:%t.dir/prec.def %t.dir/dll.obj 2>&1 | FileCheck %s --check-prefix=PRECWARN
# RUN: llvm-readobj --coff-exports %t.dir/prec1.dll | FileCheck %s --check-prefix=PREC
# RUN: lld-link /dll /noentry /out:%t.dir/prec2.dll /def:%t.dir/prec.def /export:fn_a,@2 %t.dir/dll.obj 2>&1 | FileCheck %s --check-prefix=PRECWARN
# RUN: llvm-readobj --coff-exports %t.dir/prec2.dll | FileCheck %s --check-prefix=PREC

# PRECWARN: warning: duplicate export: fn_a first seen in /def, now in /export
# PREC:     Export {
# PREC-NEXT:  Ordinal: 1
# PREC-NEXT:  Name: fn_a

# 4. Conflicting export aliases in .def warn rather than silently dropping.
# RUN: lld-link /dll /noentry /out:%t.dir/alias.dll /def:%t.dir/alias.def %t.dir/dll.obj 2>&1 | FileCheck %s --check-prefix=ALIASWARN
# ALIASWARN: warning: duplicate /def option: fn_b

# 5. .def SECTIONS takes precedence over /SECTION: regardless of CLI order.
# RUN: lld-link /dll /noentry /out:%t.dir/secprec1.dll /def:%t.dir/secprec.def /section:.mysec,RW %t.dir/dll.obj
# RUN: llvm-readobj --sections %t.dir/secprec1.dll | FileCheck %s --check-prefix=SECPREC
# RUN: lld-link /dll /noentry /out:%t.dir/secprec2.dll /section:.mysec,RW /def:%t.dir/secprec.def %t.dir/dll.obj
# RUN: llvm-readobj --sections %t.dir/secprec2.dll | FileCheck %s --check-prefix=SECPREC

# SECPREC:      Name: .mysec
# SECPREC:      Characteristics [ (0x60000040)
# SECPREC-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA (0x40)
# SECPREC-NEXT:   IMAGE_SCN_MEM_EXECUTE (0x20000000)
# SECPREC-NEXT:   IMAGE_SCN_MEM_READ (0x40000000)
# SECPREC-NEXT: ]

#--- mkdefs.py
import os, sys

d = sys.argv[1]
open(os.path.join(d, 'utf8.def'), 'wb').write(
    b"\xef\xbb\xbfDESCRIPTION 'Legacy desc'\n"
    b"SECTIONS\n"
    b"  .mysec READ WRITE SHARED\n"
    b"EXPORTS\n"
    b"  fn_a @1\n"
)
open(os.path.join(d, 'utf16.def'), 'wb').write(
    b"\xff\xfe" + "EXPORTS\n  fn_a @3\n".encode("utf-16-le")
)

#--- prec.def
EXPORTS
  fn_a @1

#--- alias.def
EXPORTS
  fn_a = fn_a
  fn_a = fn_b

#--- secprec.def
SECTIONS
  .mysec READ EXECUTE
EXPORTS
  fn_a @1

#--- dll.s
.text
.globl fn_a
fn_a:
  movl $1, %eax
  ret
.globl fn_b
fn_b:
  movl $2, %eax
  ret

.section .mysec,"dr"
.long 123
