; RUN: llc -mtriple=alpha64-pc-windows-msvc -stop-after=post-ra-pseudos < %s -o - | FileCheck %s --check-prefix=MIR
; RUN: llc -mtriple=alpha64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --hex-dump=.text - | FileCheck %s --check-prefix=OBJ

define i32 @select_reg(i32 %cond, i32 %truev, i32 %falsev) {
entry:
  %cmp = icmp ne i32 %cond, 0
  %sel = select i1 %cmp, i32 %truev, i32 %falsev
  ret i32 %sel
}

define i32 @select_imm_false(i32 %cond, i32 %truev) {
entry:
  %cmp = icmp ne i32 %cond, 0
  %sel = select i1 %cmp, i32 %truev, i32 7
  ret i32 %sel
}

; MIR-LABEL: name: select_reg
; MIR: $r0 = BISr $r17, $r17
; MIR: $r0 = CMOVEQr killed $r16, killed $r18, killed $r0
; MIR-NOT: ADDLi

; MIR-LABEL: name: select_imm_false
; MIR: $r0 = BISr $r17, $r17
; MIR: $r0 = CMOVEQi killed $r16, 7, killed $r0
; MIR-NOT: ADDLi

; OBJ: 00043146 80041246 0180fa6b
; OBJ: 00043146 80f40046 0180fa6b
