; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -stop-after=post-ra-pseudos < %s -o - | FileCheck %s --check-prefix=MIR
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -filetype=obj < %s | llvm-readobj --hex-dump=.text - | FileCheck %s --check-prefix=OBJ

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
; MIR: $r0 = ZAPNOTi killed $r16, 15
; MIR: $r18 = CMOVNEr killed $r0, killed $r17, killed $r18
; MIR: $r0 = ADDLi killed $r18, 0

; MIR-LABEL: name: select_imm_false
; MIR: $r0 = ZAPNOTi killed $r16, 15
; MIR: $r17 = CMOVEQi killed $r0, 7, killed $r17
; MIR: $r0 = ADDLi killed $r17, 0

; OBJ: 20f6014a d2041144 00104042 0180fa6b
; OBJ: 20f6014a 91f40044 00102042 0180fa6b
