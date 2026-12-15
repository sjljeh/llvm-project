// REQUIRES: x86-registered-target
///
// RUN: %clang_cl --target=x86_64-windows-msvc /c /hotpatch /Z7 -o %t.obj -- %s
// RUN: llvm-pdbutil dump -symbols %t.obj | FileCheck %s --check-prefix=HOTPATCH
// HOTPATCH: S_COMPILE3 [size = [[#]]]
// HOTPATCH: flags = security checks | hot patchable
///
// On x86_64, MSVC always emits HotPatch in S_COMPILE3.
// RUN: %clang_cl --target=x86_64-windows-msvc /c /Z7 -o %t.obj -- %s
// RUN: llvm-pdbutil dump -symbols %t.obj | FileCheck %s --check-prefix=HOTPATCH
///
// On i686, /hotpatch toggles the S_COMPILE3 HotPatch flag.
// RUN: %clang_cl --target=i686-windows-msvc /c /hotpatch /Z7 -o %t.obj -- %s
// RUN: llvm-pdbutil dump -symbols %t.obj | FileCheck %s --check-prefix=HOTPATCH
// RUN: %clang_cl --target=i686-windows-msvc /c /Z7 -o %t.obj -- %s
// RUN: llvm-pdbutil dump -symbols %t.obj | FileCheck %s --check-prefix=NO-HOTPATCH
// NO-HOTPATCH: S_COMPILE3 [size = [[#]]]
// NO-HOTPATCH-NOT: hot patchable
// NO-HOTPATCH: flags = security checks
///
// RUN: %clang_cl --target=x86_64-windows-msvc -fuse-ld=link \
// RUN:    /hotpatch -### -- %s 2>&1 \
// RUN:    | FileCheck %s --check-prefix=FUNCTIONPADMIN
// FUNCTIONPADMIN: clang{{.*}}
// FUNCTIONPADMIN: {{link[^"]*"}} 
// FUNCTIONPADMIN: -functionpadmin

int main() {
  return 0;
}
