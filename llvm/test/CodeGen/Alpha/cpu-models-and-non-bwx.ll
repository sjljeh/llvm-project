; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev4 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=NOBWX
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=21064 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=NOBWX
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=21064a -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=NOBWX
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev5 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=NOBWX
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=21164 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=NOBWX
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev56 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV56
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev6 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV6
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=21264b -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV6
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev7 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV6
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=21464 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV6
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev6 -O2 -filetype=obj < %s | llvm-readobj --hex-dump=.text - | FileCheck %s --check-prefix=RPCCOBJ

declare i64 @llvm.readcyclecounter()

; Non-BWX byte load must use ldq_u + extbl, never illegal ldbu.
define i64 @load_u8(ptr %p) {
; NOBWX-LABEL: load_u8:
; NOBWX-NOT:   ldbu
; NOBWX:       ldq_u
; NOBWX:       extbl
; NOBWX:       ret
; EV56-LABEL:  load_u8:
; EV56:        ldbu $0,0($16)
; EV56:        ret
  %v = load i8, ptr %p, align 1
  %z = zext i8 %v to i64
  ret i64 %z
}

; Non-BWX aligned word load uses ldq_u + extwl; unaligned uses extwl + extwh.
define i64 @load_u16_aligned(ptr %p) {
; NOBWX-LABEL: load_u16_aligned:
; NOBWX-NOT:   ldwu
; NOBWX:       ldq_u
; NOBWX:       extwl
; NOBWX:       ret
  %v = load i16, ptr %p, align 2
  %z = zext i16 %v to i64
  ret i64 %z
}

define i64 @load_u16_unaligned(ptr %p) {
; NOBWX-LABEL: load_u16_unaligned:
; NOBWX-NOT:   ldwu
; NOBWX:       ldq_u
; NOBWX:       ldq_u
; NOBWX-DAG:   extwl
; NOBWX-DAG:   extwh
; NOBWX:       bis
; NOBWX:       ret
  %v = load i16, ptr %p, align 1
  %z = zext i16 %v to i64
  ret i64 %z
}

; Non-BWX byte store uses ldq_u + insbl + mskbl + bis + stq_u.
define void @store_i8(ptr %p, i8 %v) {
; NOBWX-LABEL: store_i8:
; NOBWX-NOT:   stb
; NOBWX:       ldq_u
; NOBWX-DAG:   insbl
; NOBWX-DAG:   mskbl
; NOBWX:       bis
; NOBWX:       stq_u
; NOBWX:       ret
; EV56-LABEL:  store_i8:
; EV56:        stb $17,0($16)
; EV56:        ret
  store i8 %v, ptr %p, align 1
  ret void
}

; Non-BWX aligned word store uses ldq_u + inswl + mskwl + bis + stq_u.
define void @store_i16_aligned(ptr %p, i16 %v) {
; NOBWX-LABEL: store_i16_aligned:
; NOBWX-NOT:   stw
; NOBWX:       ldq_u
; NOBWX-DAG:   inswl
; NOBWX-DAG:   mskwl
; NOBWX:       bis
; NOBWX:       stq_u
; NOBWX:       ret
  store i16 %v, ptr %p, align 2
  ret void
}

; Pre-EV6 FP select must terminate cleanly using base EV4 fcmov* (no hang!),
; closing the trap shadow before self-modifying fcmovne per Alpha ARM 4.7.7.3.
define double @fselect_fpcond(double %a, double %b, double %x, double %y) {
; NOBWX-LABEL: fselect_fpcond:
; NOBWX:       cmptlt/su
; NOBWX:       trapb
; NOBWX:       {{fcmoveq|fcmovne}}
; NOBWX:       ret
; EV6-LABEL:   fselect_fpcond:
; EV6:         cmptlt/su
; EV6:         {{fcmoveq|fcmovne}}
; EV6-NOT:     trapb
; EV6:         ret
  %c = fcmp olt double %a, %b
  %r = select i1 %c, double %x, double %y
  ret double %r
}

; Pre-EV6 integer-conditioned FP select lowers via diamond branch; EV6+ normalizes
; the condition via cmpeq to avoid the -0.0 fcmov hazard.
define double @fselect_intcond(i64 %c, double %x, double %y) {
; NOBWX-LABEL: fselect_intcond:
; NOBWX-NOT:   itoft
; NOBWX:       {{beq|bne}}
; NOBWX:       ret
; EV6-LABEL:   fselect_intcond:
; EV6:         cmpeq
; EV6:         itoft
; EV6:         {{fcmoveq|fcmovne}}
; EV6:         ret
  %b = icmp ne i64 %c, 0
  %r = select i1 %b, double %x, double %y
  ret double %r
}

; IEEE FP conversions must not enable /sui (inexact trap) by default.
define float @conv_i64_f32_f64(i64 %x, double %d) {
; NOBWX-LABEL: conv_i64_f32_f64:
; NOBWX-NOT:   /sui
; NOBWX:       cvtqt
; NOBWX:       addt/su
; NOBWX:       cvtts/su
; NOBWX:       trapb
; NOBWX:       ret
; EV6-LABEL:   conv_i64_f32_f64:
; EV6-NOT:     /sui
; EV6:         cvtqt
; EV6:         addt/su
; EV6:         cvtts/su
; EV6-NOT:     trapb
; EV6:         ret
  %fd = sitofp i64 %x to double
  %sum = fadd double %fd, %d
  %r = fptrunc double %sum to float
  ret float %r
}

; RPCC must encode Rb = $31 (0x601fc000 little-endian: 00c01f60).
define i64 @read_pcc() {
; EV6-LABEL: read_pcc:
; EV6:       rpcc $0
; EV6:       ret
; RPCCOBJ:   00c01f60
  %c = call i64 @llvm.readcyclecounter()
  ret i64 %c
}
