# REQUIRES: x86
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc %t.dir/test.s -filetype=obj -o %t.dir/test.obj

# LIBRARY without extension appends .dll in the PE Export Directory (matching link.exe)
# and warns (LNK4070) when it differs from /out:; /ignore:4070 suppresses and /wx:4070 promotes it.
# RUN: lld-link /dll /noentry /def:%t.dir/noext.def /out:%t.dir/other.dll %t.dir/test.obj 2>&1 | FileCheck --check-prefix=WARN %s
# RUN: lld-link /dll /noentry /ignore:4070 /def:%t.dir/noext.def /out:%t.dir/other-ign.dll %t.dir/test.obj 2>&1 | count 0
# RUN: not lld-link /dll /noentry /wx:4070 /def:%t.dir/noext.def /out:%t.dir/other-wx.dll %t.dir/test.obj 2>&1 | FileCheck --check-prefix=ERR4070 %s
# RUN: llvm-objdump -p %t.dir/other.dll | FileCheck --check-prefix=NOEXT %s
# WARN: warning: /out:custom_lib_name.dll directive in .def differs from output filename 'other.dll'; the module keeps the .def name in its exports
# ERR4070: error: /out:custom_lib_name.dll directive in .def differs from output filename 'other-wx.dll'; the module keeps the .def name in its exports
# NOEXT: DLL name: custom_lib_name.dll

# LIBRARY with an explicit extension preserves it verbatim.
# RUN: lld-link /dll /noentry /def:%t.dir/withext.def /out:%t.dir/other2.dll %t.dir/test.obj
# RUN: llvm-objdump -p %t.dir/other2.dll | FileCheck --check-prefix=WITHEXT %s
# WITHEXT: DLL name: custom_lib_name.ocx

# NAME without extension on an EXE appends .exe.
# RUN: lld-link /subsystem:console /entry:foo /def:%t.dir/exe.def /out:%t.dir/other.exe %t.dir/test.obj
# RUN: llvm-objdump -p %t.dir/other.exe | FileCheck --check-prefix=EXE %s
# EXE: DLL name: custom_app_name.exe

# Import-library-only /def: with /out:*.lib must not emit a spurious /out: warning.
# RUN: lld-link /machine:x64 /def:%t.dir/noext.def /out:%t.dir/other.lib 2>&1 | count 0

#--- test.s
        .text
        .globl foo
foo:
        retq

#--- noext.def
LIBRARY custom_lib_name
EXPORTS
  foo

#--- withext.def
LIBRARY custom_lib_name.ocx
EXPORTS
  foo

#--- exe.def
NAME custom_app_name
EXPORTS
  foo
