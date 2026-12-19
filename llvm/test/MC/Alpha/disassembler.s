# REQUIRES: alpha-registered-target
# RUN: split-file %s %t

# 1. Verify assembly output (-S) prints real MCInst mnemonics with zero raw .long words.
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu %t/roundtrip.s -o - \
# RUN:   | FileCheck %s --check-prefix=ASM

# 2. Verify assemble -> object -> llvm-objdump -d round-trip across the full Alpha ISA.
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/roundtrip.s -o %t/roundtrip.o
# RUN: llvm-objdump -d --no-print-imm-hex %t/roundtrip.o | FileCheck %s --check-prefix=OBJDUMP

# 3. Verify raw instruction word disassembly via llvm-mc --disassemble.
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu --disassemble %t/bytes.txt \
# RUN:   | FileCheck %s --check-prefix=DISASM

# ASM-NOT: .long
# ASM: addq $1,$2,$3
# ASM: addl/v $1,5,$3
# ASM: s4addq $4,$5,$6
# ASM: cmoveq $1,$2,$3
# ASM: extqh $1,4,$3
# ASM: insbl $1,$2,$3
# ASM: mskqh $1,4,$3
# ASM: zap $1,15,$2
# ASM: zapnot $1,$2,$3
# ASM: lda $0,16($30)
# ASM: ldq $1,-8($30)
# ASM: stq $1,-8($30)
# ASM: ldbu $1,4($2)
# ASM: ldwu $1,6($2)
# ASM: stb $1,4($2)
# ASM: stw $1,6($2)
# ASM: ldq_u $1,8($16)
# ASM: stq_u $1,8($16)
# ASM: ldl_l $0,0($1)
# ASM: ldq_l $2,8($3)
# ASM: stl_c $0,0($1)
# ASM: stq_c $2,8($3)
# ASM: sextb $1,$2
# ASM: sextw $1,$2
# ASM: ctpop $1,$2
# ASM: ctlz $3,$4
# ASM: cttz $5,$6
# ASM: perr $1,$2,$3
# ASM: unpkbw $1,$2
# ASM: minsb8 $1,$2,$3
# ASM: maxsw4 $1,7,$3
# ASM: amask $1,$2
# ASM: implver $0
# ASM: rpcc $0
# ASM: rpcc $0,($1)
# ASM: trapb
# ASM: excb
# ASM: mb
# ASM: wmb
# ASM: fetch 0($16)
# ASM: fetch_m 0($16)
# ASM: ecb ($16)
# ASM: wh64 ($16)
# ASM: wh64en ($16)
# ASM: unop
# ASM: itofs $1,$f2
# ASM: itoft $1,$f2
# ASM: ftois $f2,$1
# ASM: ftoit $f2,$1
# ASM: adds/su $f0,$f1,$f2
# ASM: adds/sui $f0,$f1,$f2
# ASM: subt/c $f4,$f5,$f6
# ASM: mult/d $f6,$f7,$f8
# ASM: divt/su $f8,$f9,$f10
# ASM: sqrts/su $f1,$f2
# ASM: sqrtt/sui $f2,$f3
# ASM: cmpteq/su $f0,$f1,$f2
# ASM: cmptlt $f0,$f1,$f2
# ASM: cpys $f0,$f1,$f2
# ASM: cpysn $f0,$f1,$f2
# ASM: cpyse $f0,$f1,$f2
# ASM: fcmoveq $f0,$f1,$f2
# ASM: cvtlq $f1,$f2
# ASM: cvtql $f2,$f3
# ASM: cvtqt/sui $f3,$f4
# ASM: cvttq/svc $f4,$f5
# ASM: cvtst/s $f5,$f6
# ASM: cvtts/sui $f6,$f7
# ASM: mf_fpcr $f0
# ASM: mt_fpcr $f1
# ASM: call_pal 131
# ASM: beq $16,2
# ASM: fbeq $f0,1
# ASM: jmp $31,($27),0
# ASM: jsr $26,($27),0
# ASM: jsr_coroutine $26,($27),0
# ASM: ret

# OBJDUMP:      <alpha_isa>:
# OBJDUMP:      addq $1,$2,$3
# OBJDUMP-NEXT: addl/v $1,5,$3
# OBJDUMP-NEXT: s4addq $4,$5,$6
# OBJDUMP-NEXT: cmoveq $1,$2,$3
# OBJDUMP-NEXT: extqh $1,4,$3
# OBJDUMP-NEXT: insbl $1,$2,$3
# OBJDUMP-NEXT: mskqh $1,4,$3
# OBJDUMP-NEXT: zap $1,15,$2
# OBJDUMP-NEXT: zapnot $1,$2,$3
# OBJDUMP-NEXT: lda $0,16($30)
# OBJDUMP-NEXT: ldq $1,-8($30)
# OBJDUMP-NEXT: stq $1,-8($30)
# OBJDUMP-NEXT: ldbu $1,4($2)
# OBJDUMP-NEXT: ldwu $1,6($2)
# OBJDUMP-NEXT: stb $1,4($2)
# OBJDUMP-NEXT: stw $1,6($2)
# OBJDUMP-NEXT: ldq_u $1,8($16)
# OBJDUMP-NEXT: stq_u $1,8($16)
# OBJDUMP-NEXT: ldl_l $0,0($1)
# OBJDUMP-NEXT: ldq_l $2,8($3)
# OBJDUMP-NEXT: stl_c $0,0($1)
# OBJDUMP-NEXT: stq_c $2,8($3)
# OBJDUMP-NEXT: sextb $1,$2
# OBJDUMP-NEXT: sextw $1,$2
# OBJDUMP-NEXT: ctpop $1,$2
# OBJDUMP-NEXT: ctlz $3,$4
# OBJDUMP-NEXT: cttz $5,$6
# OBJDUMP-NEXT: perr $1,$2,$3
# OBJDUMP-NEXT: unpkbw $1,$2
# OBJDUMP-NEXT: minsb8 $1,$2,$3
# OBJDUMP-NEXT: maxsw4 $1,7,$3
# OBJDUMP-NEXT: amask $1,$2
# OBJDUMP-NEXT: implver $0
# OBJDUMP-NEXT: rpcc $0
# OBJDUMP-NEXT: rpcc $0,($1)
# OBJDUMP-NEXT: trapb
# OBJDUMP-NEXT: excb
# OBJDUMP-NEXT: mb
# OBJDUMP-NEXT: wmb
# OBJDUMP-NEXT: fetch 0($16)
# OBJDUMP-NEXT: fetch_m 0($16)
# OBJDUMP-NEXT: ecb ($16)
# OBJDUMP-NEXT: wh64 ($16)
# OBJDUMP-NEXT: wh64en ($16)
# OBJDUMP-NEXT: unop
# OBJDUMP-NEXT: itofs $1,$f2
# OBJDUMP-NEXT: itoft $1,$f2
# OBJDUMP-NEXT: ftois $f2,$1
# OBJDUMP-NEXT: ftoit $f2,$1
# OBJDUMP-NEXT: adds/su $f0,$f1,$f2
# OBJDUMP-NEXT: adds/sui $f0,$f1,$f2
# OBJDUMP-NEXT: subt/c $f4,$f5,$f6
# OBJDUMP-NEXT: mult/d $f6,$f7,$f8
# OBJDUMP-NEXT: divt/su $f8,$f9,$f10
# OBJDUMP-NEXT: sqrts/su $f1,$f2
# OBJDUMP-NEXT: sqrtt/sui $f2,$f3
# OBJDUMP-NEXT: cmpteq/su $f0,$f1,$f2
# OBJDUMP-NEXT: cmptlt $f0,$f1,$f2
# OBJDUMP-NEXT: cpys $f0,$f1,$f2
# OBJDUMP-NEXT: cpysn $f0,$f1,$f2
# OBJDUMP-NEXT: cpyse $f0,$f1,$f2
# OBJDUMP-NEXT: fcmoveq $f0,$f1,$f2
# OBJDUMP-NEXT: cvtlq $f1,$f2
# OBJDUMP-NEXT: cvtql $f2,$f3
# OBJDUMP-NEXT: cvtqt/sui $f3,$f4
# OBJDUMP-NEXT: cvttq/svc $f4,$f5
# OBJDUMP-NEXT: cvtst/s $f5,$f6
# OBJDUMP-NEXT: cvtts/sui $f6,$f7
# OBJDUMP-NEXT: mf_fpcr $f0
# OBJDUMP-NEXT: mt_fpcr $f1
# OBJDUMP-NEXT: call_pal 131
# OBJDUMP-NEXT: beq $16,2
# OBJDUMP-NEXT: fbeq $f0,1
# OBJDUMP-NEXT: br $31,0
# OBJDUMP-NEXT: bsr $26,0
# OBJDUMP-NEXT: jmp $31,($27),0
# OBJDUMP-NEXT: jsr $26,($27),0
# OBJDUMP-NEXT: jsr_coroutine $26,($27),0
# OBJDUMP-NEXT: ret $31,($26),1

# DISASM:      addq $1,$2,$3
# DISASM-NEXT: addl/v $1,5,$3
# DISASM-NEXT: lda $0,16($30)
# DISASM-NEXT: unop
# DISASM-NEXT: ldq_u $1,8($16)
# DISASM-NEXT: stq_u $1,8($16)
# DISASM-NEXT: ldbu $1,4($2)
# DISASM-NEXT: sextb $1,$2
# DISASM-NEXT: ctpop $1,$2
# DISASM-NEXT: itofs $1,$f2
# DISASM-NEXT: ftoit $f2,$1
# DISASM-NEXT: adds/su $f0,$f1,$f2
# DISASM-NEXT: adds/sui $f0,$f1,$f2
# DISASM-NEXT: mf_fpcr $f0
# DISASM-NEXT: mt_fpcr $f1
# DISASM-NEXT: rpcc $0
# DISASM-NEXT: rpcc $0,($1)
# DISASM-NEXT: trapb
# DISASM-NEXT: excb
# DISASM-NEXT: mb
# DISASM-NEXT: wmb
# DISASM-NEXT: ret $31,($26),1
# DISASM-NEXT: call_pal 131
# DISASM-NEXT: amask $1,$2
# DISASM-NEXT: implver $0
# DISASM-NEXT: minsb8 $1,$2,$3

#--- roundtrip.s
.text
.globl alpha_isa
alpha_isa:
  addq $1, $2, $3
  addl/v $1, 5, $3
  s4addq $4, $5, $6
  cmoveq $1, $2, $3
  extqh $1, 4, $3
  insbl $1, $2, $3
  mskqh $1, 4, $3
  zap $1, 15, $2
  zapnot $1, $2, $3
  lda $0, 16($30)
  ldq $1, -8($30)
  stq $1, -8($30)
  ldbu $1, 4($2)
  ldwu $1, 6($2)
  stb $1, 4($2)
  stw $1, 6($2)
  ldq_u $1, 8($16)
  stq_u $1, 8($16)
  ldl_l $0, 0($1)
  ldq_l $2, 8($3)
  stl_c $0, 0($1)
  stq_c $2, 8($3)
  sextb $1, $2
  sextw $1, $2
  ctpop $1, $2
  ctlz $3, $4
  cttz $5, $6
  perr $1, $2, $3
  unpkbw $1, $2
  minsb8 $1, $2, $3
  maxsw4 $1, 7, $3
  amask $1, $2
  implver $0
  rpcc $0
  rpcc $0, ($1)
  trapb
  excb
  mb
  wmb
  fetch 0($16)
  fetch_m 0($16)
  ecb ($16)
  wh64 ($16)
  wh64en ($16)
  unop
  itofs $1, $f2
  itoft $1, $f2
  ftois $f2, $1
  ftoit $f2, $1
  adds/su $f0, $f1, $f2
  adds/sui $f0, $f1, $f2
  subt/c $f4, $f5, $f6
  mult/d $f6, $f7, $f8
  divt/su $f8, $f9, $f10
  sqrts/su $f1, $f2
  sqrtt/sui $f2, $f3
  cmpteq/su $f0, $f1, $f2
  cmptlt $f0, $f1, $f2
  cpys $f0, $f1, $f2
  cpysn $f0, $f1, $f2
  cpyse $f0, $f1, $f2
  fcmoveq $f0, $f1, $f2
  cvtlq $f1, $f2
  cvtql $f2, $f3
  cvtqt/sui $f3, $f4
  cvttq/svc $f4, $f5
  cvtst/s $f5, $f6
  cvtts/sui $f6, $f7
  mf_fpcr $f0
  mt_fpcr $f1
  call_pal 0x83
  beq $16, 2
  fbeq $f0, 1
  br $31, 0
  bsr $26, 0
  jmp $31, ($27), 0
  jsr $26, ($27), 0
  jsr_coroutine $26, ($27), 0
  ret

#--- bytes.txt
0x03 0x04 0x22 0x40
0x03 0xb8 0x20 0x40
0x10 0x00 0x1e 0x20
0x00 0x00 0xfe 0x2f
0x08 0x00 0x30 0x2c
0x08 0x00 0x30 0x3c
0x04 0x00 0x22 0x28
0x02 0x00 0xe1 0x73
0x02 0x06 0xe1 0x73
0x82 0x00 0x3f 0x50
0x01 0x0e 0x5f 0x70
0x02 0xb0 0x01 0x58
0x02 0xf0 0x01 0x58
0xa0 0x04 0x00 0x5c
0x81 0x04 0x21 0x5c
0x00 0xc0 0x1f 0x60
0x00 0xc0 0x01 0x60
0x00 0x00 0x00 0x60
0x00 0x04 0x00 0x60
0x00 0x40 0x00 0x60
0x00 0x44 0x00 0x60
0x01 0x80 0xfa 0x6b
0x83 0x00 0x00 0x00
0x22 0x0c 0xe1 0x47
0x80 0x3d 0xe0 0x47
0x03 0x07 0x22 0x70
