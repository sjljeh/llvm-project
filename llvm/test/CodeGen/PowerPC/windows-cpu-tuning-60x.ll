; REQUIRES: powerpc-registered-target
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=PPC601
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=601 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=PPC601
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=603 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=PPC60X
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=604 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=PPC60X
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=750 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=PPC60X

; PowerPC 601 (the Windows NT baseline) lacks stfiwx and reads the Real-Time
; Clock via mfspr 4/5 (RTCU/RTCL). PowerPC 603/604/750 implement stfiwx and
; read the Time Base via user-mode mftb (269/268).

define i32 @fptosi_double(double %x) {
; PPC601-LABEL: ..fptosi_double:
; PPC601:       fctiwz
; PPC601-NOT:   stfiwx
; PPC601:       stfd
; PPC601:       blr
;
; PPC60X-LABEL: ..fptosi_double:
; PPC60X:       fctiwz
; PPC60X:       stfiwx
; PPC60X:       blr
  %r = fptosi double %x to i32
  ret i32 %r
}

define i64 @read_clock() {
; PPC601-LABEL: ..read_clock:
; PPC601:       mfrtcu {{[0-9]+}}
; PPC601:       mfrtcl {{[0-9]+}}
; PPC601:       mfrtcu {{[0-9]+}}
; PPC601-NOT:   mftb
; PPC601:       blr
;
; PPC60X-LABEL: ..read_clock:
; PPC60X:       mftbu {{[0-9]+}}
; PPC60X:       mftb {{[0-9]+}}
; PPC60X:       mftbu {{[0-9]+}}
; PPC60X:       blr
  %c = call i64 @llvm.readcyclecounter()
  ret i64 %c
}

declare i64 @llvm.readcyclecounter()
