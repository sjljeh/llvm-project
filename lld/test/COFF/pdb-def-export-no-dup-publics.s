# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -triple=i386-windows-msvc -filetype=obj test.s -o test.obj
# RUN: lld-link /dll /safeseh:no /debug /pdb:out.pdb /pdbstripped:out_stripped.pdb \
# RUN:   /def:test.def /entry:DllEntry /out:out.dll test.obj
# RUN: llvm-pdbutil dump --publics out.pdb | FileCheck %s --implicit-check-not='S_PUB32'
# RUN: llvm-pdbutil dump --publics out_stripped.pdb | FileCheck %s --implicit-check-not='S_PUB32'

# Verify genuine user COFF weak externals and /alternatename: aliases are NOT
# dropped from PDB S_PUB32 publics even when passed to /entry:.
# RUN: llvm-mc -triple=i386-windows-msvc -filetype=obj weak_entry.s -o weak_entry.obj
# RUN: lld-link /safeseh:no /debug /pdb:weak.pdb /entry:WeakEntry /subsystem:console \
# RUN:   /nodefaultlib /out:weak.exe weak_entry.obj
# RUN: llvm-pdbutil dump --publics weak.pdb | FileCheck %s --check-prefix=WEAK --implicit-check-not='S_PUB32'

# Verify that undecorated .def export names and /entry names resolved via
# SymbolTable::mangleMaybe to decorated stdcall/fastcall symbols do not emit
# duplicate undecorated S_PUB32 entries in full or stripped PDBs.

# CHECK-DAG: S_PUB32 {{.*}} `_DllEntry@12`
# CHECK-DAG: S_PUB32 {{.*}} `_FooStd@4`
# CHECK-DAG: S_PUB32 {{.*}} `@BarFast@8`
# CHECK-DAG: S_PUB32 {{.*}} `_BazCdecl`

# WEAK-DAG: S_PUB32 {{.*}} `_RealEntry`
# WEAK-DAG: S_PUB32 {{.*}} `_WeakEntry`

#--- test.def
LIBRARY test.dll
EXPORTS
  FooStd
  BarFast
  BazCdecl

#--- test.s
.text
.globl _DllEntry@12, _FooStd@4, @BarFast@8, _BazCdecl
_DllEntry@12:
  ret $12
_FooStd@4:
  ret $4
@BarFast@8:
  ret
_BazCdecl:
  ret

#--- weak_entry.s
.text
.globl _RealEntry
_RealEntry:
  ret
.weak _WeakEntry
.set _WeakEntry, _RealEntry
