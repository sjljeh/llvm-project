; REQUIRES: aarch64-registered-target
; Verify default AArch64 ISA extensions accepted by Microsoft armasm64 without
; extra architecture flags.
; RUN: llvm-armasm64 %s %t.obj
; RUN: llvm-objdump -d --mattr=+all %t.obj | FileCheck %s

        AREA |.text|, CODE, READONLY
        EXPORT isa_exts
isa_exts PROC
        ; +rand
        mrs x0, rndr
        mrs x1, rndrrs
        ; +cssc
        cnt x0, x1
        smax x0, x1, x2
        abs x0, x1
        ctz x0, x1
        ; +rcpc-immo
        ldapur x0, [x1, #8]
        stlur x0, [x1, #8]
        ; +jsconv
        fjcvtzs w0, d0
        ; +complxnum
        fcmla v0.4s, v1.4s, v2.4s, #90
        ; +fptoint
        frint32z d0, d1
        frint64x s0, s1
        ; +f32mm, +f64mm
        fmmla z0.s, z1.s, z2.s
        fmmla z0.d, z1.d, z2.d
        ; +sve2-aes, +sve2-sha3, +sve2-sm4, +sve2-bitperm
        aese z0.b, z0.b, z1.b
        rax1 z0.d, z1.d, z2.d
        sm4e z0.s, z0.s, z1.s
        bdep z0.d, z1.d, z2.d
        ; +predres
        cfp rctx, x0
        dvp rctx, x0
        cpp rctx, x0
        ; +altnzcv
        axflag
        xaflag
        ; +tracev8.4, +ras
        tsb csync
        esb
        ; +xs
        dsb nshnxs
        ; +bf16
        bfdot z0.s, z1.h, z2.h
        bfmmla z0.s, z1.h, z2.h
        ret
        ENDP
        END

; CHECK-LABEL: <isa_exts>:
; CHECK:       mrs x0, RNDR
; CHECK:       mrs x1, RNDRRS
; CHECK:       cnt x0, x1
; CHECK:       smax x0, x1, x2
; CHECK:       abs x0, x1
; CHECK:       ctz x0, x1
; CHECK:       ldapur x0, [x1, #0x8]
; CHECK:       stlur x0, [x1, #0x8]
; CHECK:       fjcvtzs w0, d0
; CHECK:       fcmla v0.4s, v1.4s, v2.4s, #90
; CHECK:       frint32z d0, d1
; CHECK:       frint64x s0, s1
; CHECK:       fmmla z0.s, z1.s, z2.s
; CHECK:       fmmla z0.d, z1.d, z2.d
; CHECK:       aese z0.b, z0.b, z1.b
; CHECK:       rax1 z0.d, z1.d, z2.d
; CHECK:       sm4e z0.s, z0.s, z1.s
; CHECK:       bdep z0.d, z1.d, z2.d
; CHECK:       cfp rctx, x0
; CHECK:       dvp rctx, x0
; CHECK:       cpp rctx, x0
; CHECK:       axflag
; CHECK:       xaflag
; CHECK:       tsb csync
; CHECK:       esb
; CHECK:       dsb nshnxs
; CHECK:       bfdot z0.s, z1.h, z2.h
; CHECK:       bfmmla z0.s, z1.h, z2.h
; CHECK:       ret
