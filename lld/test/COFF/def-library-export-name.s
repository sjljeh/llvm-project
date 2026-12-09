# REQUIRES: x86
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc %t.dir/test.s -filetype=obj -o %t.dir/test.obj

# LIBRARY without extension appends .dll in the PE Export Directory (matching link.exe).
# RUN: lld-link /dll /noentry /def:%t.dir/noext.def /out:%t.dir/other.dll %t.dir/test.obj
# RUN: llvm-objdump -p %t.dir/other.dll | FileCheck --check-prefix=NOEXT %s
# NOEXT: DLL name: custom_lib_name.dll

# LIBRARY with an explicit extension preserves it verbatim.
# RUN: lld-link /dll /noentry /def:%t.dir/withext.def /out:%t.dir/other2.dll %t.dir/test.obj
# RUN: llvm-objdump -p %t.dir/other2.dll | FileCheck --check-prefix=WITHEXT %s
# WITHEXT: DLL name: custom_lib_name.ocx

# NAME without extension on an EXE appends .exe.
# RUN: lld-link /subsystem:console /entry:foo /def:%t.dir/exe.def /out:%t.dir/other.exe %t.dir/test.obj
# RUN: llvm-objdump -p %t.dir/other.exe | FileCheck --check-prefix=EXE %s
# EXE: DLL name: custom_app_name.exe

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
