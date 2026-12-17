// RUN: split-file %s %t
// RUN: llvm-mc -triple=riscv64-pc-windows-msvc -mattr=+c,+d,+zicfiss,+zcmop,+experimental-zicfilp,+v -filetype=obj %t/packed_only.s -o %t/packed_only.obj
// RUN: llvm-readobj --sections --unwind %t/packed_only.obj | FileCheck %s --check-prefix=PACKED-ONLY
// RUN: llvm-mc -triple=riscv64-pc-windows-msvc -mattr=+c,+d,+zicfiss,+zcmop,+experimental-zicfilp,+v -filetype=obj %t/all_opcodes.s -o %t/all_opcodes.obj
// RUN: llvm-readobj --unwind %t/all_opcodes.obj | FileCheck %s --check-prefix=ALL

//--- packed_only.s
// Spec §5.3 Example A: Standard Small Function -> Packed .pdata (0x07808081), ZERO .xdata!
// Length = 64 B (32 * 2B), FrameSize = 48 (3 * 16), RegI = 2 (s1, s2), RegF = 0, H = 0, CR = 3.
  .text
  .globl example_a_packed
  .p2align 1
example_a_packed:
  .seh_proc example_a_packed
  addi sp, sp, -48
  .seh_stackalloc_c 48
  sd s1, 16(sp)
  .seh_save_reg_c s1, 16
  sd s2, 24(sp)
  .seh_save_reg_c s2, 24
  sd fp, 32(sp)
  .seh_save_reg_c fp, 32
  sd ra, 40(sp)
  .seh_save_reg_c ra, 40
  .option push
  .option exact
  addi fp, sp, 32
  .option pop
  .seh_add_fp 32
  .seh_endprologue
  // 38 bytes of body (19 x 2-byte c.nop) so total length = 14 + 38 + 12 = 64 bytes.
  .rept 19
  c.nop
  .endr
  .seh_startepilogue
  ld ra, 40(sp)
  .seh_save_reg_c ra, 40
  ld fp, 32(sp)
  .seh_save_reg_c fp, 32
  ld s2, 24(sp)
  .seh_save_reg_c s2, 24
  ld s1, 16(sp)
  .seh_save_reg_c s1, 16
  addi sp, sp, 48
  .seh_stackalloc_c 48
  ret
  .seh_nop_c
  .seh_endepilogue
  .seh_endproc

// PACKED-ONLY: Sections [
// PACKED-ONLY:   Name: .pdata
// PACKED-ONLY-NOT: Name: .xdata
// PACKED-ONLY: UnwindInformation [
// PACKED-ONLY:   RuntimeFunction {
// PACKED-ONLY:     UnwindData: 0x7808081
// PACKED-ONLY:     Flag: 1
// PACKED-ONLY:     Fragment: No
// PACKED-ONLY:     FunctionLength: 64
// PACKED-ONLY:     RegI: 2
// PACKED-ONLY:     RegF: 0
// PACKED-ONLY:     HomedParameters: No
// PACKED-ONLY:     CR: 3 (Chained)
// PACKED-ONLY:     FrameSize: 48
// PACKED-ONLY:   }

//--- all_opcodes.s
  .text

// 1. Spec §5.3 Example B: Large Split-SP + __chkstk + shared epilog + __CxxFrameHandler4.
  .globl example_b_split_sp
  .p2align 1
example_b_split_sp:
  .seh_proc example_b_split_sp
  .seh_handler __CxxFrameHandler4, @unwind, @except
  addi sp, sp, -32
  .seh_stackalloc_c 32
  fsd fs0, 0(sp)
  .seh_save_freg_c fs0, 0
  sd s1, 8(sp)
  .seh_save_reg_c s1, 8
  sd fp, 16(sp)
  .seh_save_reg_c fp, 16
  sd ra, 24(sp)
  .seh_save_reg_c ra, 24
  .option push
  .option exact
  addi fp, sp, 16
  .option pop
  .seh_add_fp 16
  .option push
  .option exact
  lui t1, 2
  .seh_nop
  addi t1, t1, -32
  .seh_nop
  jal t0, __chkstk
  .seh_nop
  .option pop
  sub sp, sp, t1
  .seh_stackalloc_chkstk 8160
  .seh_endprologue
  c.nop
  .seh_startepilogue
  addi sp, fp, -16
  .seh_add_fp 16
  ld ra, 24(sp)
  .seh_save_reg_c ra, 24
  ld fp, 16(sp)
  .seh_save_reg_c fp, 16
  ld s1, 8(sp)
  .seh_save_reg_c s1, 8
  fld fs0, 0(sp)
  .seh_save_freg_c fs0, 0
  addi sp, sp, 32
  .seh_stackalloc_c 32
  ret
  .seh_endepilogue_c
  .seh_handlerdata
  .word 0
  .text
  .seh_endproc

// 2. Packed Fragment (Flag=2, no epilogue), Zicfiss (CR=2), and Homed (H=1) variants.
  .globl packed_fragment
  .p2align 1
packed_fragment:
  .seh_proc packed_fragment
  addi sp, sp, -32
  .seh_stackalloc_c 32
  fsd fs0, 0(sp)
  .seh_save_freg_c fs0, 0
  sd s1, 8(sp)
  .seh_save_reg_c s1, 8
  sd fp, 16(sp)
  .seh_save_reg_c fp, 16
  sd ra, 24(sp)
  .seh_save_reg_c ra, 24
  .option push
  .option exact
  addi fp, sp, 16
  .option pop
  .seh_add_fp 16
  .seh_endprologue
  c.nop
  .seh_endproc

  .globl packed_zicfiss_homed
  .p2align 1
packed_zicfiss_homed:
  .seh_proc packed_zicfiss_homed
  c.sspush ra
  .seh_sspush_ra_c
  addi sp, sp, -80
  .seh_stackalloc_c 80
  sd fp, 0(sp)
  .seh_save_reg_c fp, 0
  sd ra, 8(sp)
  .seh_save_reg_c ra, 8
  // Homed a0..a7 at [sp+16..sp+72] (8 x 2-byte c.sdsp)
  sd a0, 16(sp)
  .seh_nop_c
  sd a1, 24(sp)
  .seh_nop_c
  sd a2, 32(sp)
  .seh_nop_c
  sd a3, 40(sp)
  .seh_nop_c
  sd a4, 48(sp)
  .seh_nop_c
  sd a5, 56(sp)
  .seh_nop_c
  sd a6, 64(sp)
  .seh_nop_c
  sd a7, 72(sp)
  .seh_nop_c
  mv fp, sp
  .seh_set_fp_c
  .seh_endprologue
  c.nop
  .seh_startepilogue
  ld t0, 8(sp)
  .seh_save_reg_c ra, 8
  ld fp, 0(sp)
  .seh_save_reg_c fp, 0
  addi sp, sp, 80
  .seh_stackalloc_c 80
  c.sspopchk t0
  .seh_sspush_ra_c
  jr t0
  .seh_endepilogue_c
  .seh_endproc

// 3. Packed Asymmetric 512 B (2B c.addi16sp -512 in prolog; 4B addi +512 in epilog).
  .globl packed_asymmetric_512
  .p2align 1
packed_asymmetric_512:
  .seh_proc packed_asymmetric_512
  addi sp, sp, -512
  .seh_stackalloc_c 512
  sd ra, 504(sp)
  .seh_save_reg_c ra, 504
  .seh_endprologue
  c.nop
  .seh_startepilogue
  ld ra, 504(sp)
  .seh_save_reg_c ra, 504
  addi sp, sp, 512
  .seh_stackalloc 512
  ret
  .seh_endepilogue_c
  .seh_endproc

// 4. Comprehensive opcode coverage: LPAD, SSPUSH_RA, ALLOC_S/M/L, SAVE_REG/FREG,
//    SAVE_NEXT_C/SAVE_NEXT, SAVE_REG_FAR (w=0 int, w=1 FP), SET_FP, ADD_FP_W,
//    ALLOC_V, SAVE_VREG (LMUL 1/2/4/8), multi-epilog, END_RET.
  .globl all_unpacked_opcodes
  .p2align 2
all_unpacked_opcodes:
  .seh_proc all_unpacked_opcodes
  lpad 0
  .seh_lpad
  .option push
  .option exact
  sspush ra
  .seh_sspush_ra
  addi sp, sp, -512
  .seh_stackalloc 512
  addi sp, sp, -1024
  .seh_stackalloc 1024
  lui t1, 1
  sub sp, sp, t1
  .seh_stackalloc_w 4096
  lui t1, 16
  sub sp, sp, t1
  .seh_stackalloc_l 65536
  sd s1, 512(sp)
  .seh_save_reg s1, 512
  sd s2, 520(sp)
  .seh_save_next
  fsd fs0, 528(sp)
  .seh_save_freg fs0, 528
  .option pop
  sd s3, 16(sp)
  .seh_save_reg_c s3, 16
  sd s4, 24(sp)
  .seh_save_next_c
  .option push
  .option exact
  // SAVE_REG_FAR w=0 (8B): add + sd
  add t1, sp, t2
  sd s5, 0(t1)
  .seh_save_reg_far s5, 4096, 0
  // SAVE_REG_FAR w=1 (12B): lui + add + fsd
  lui t1, 1
  add t1, sp, t1
  fsd fs1, 0(t1)
  .seh_save_reg_far fs1, 4096, 1
  addi fp, sp, 0
  .seh_set_fp
  lui t1, 1
  add fp, sp, t1
  .seh_add_fp_w 4096
  sub sp, sp, t1
  .seh_alloc_v 2
  vs1r.v v8, (sp)
  .seh_save_vreg v8, 1, 0
  vs2r.v v10, (sp)
  .seh_save_vreg v10, 2, 1
  vs4r.v v12, (sp)
  .seh_save_vreg v12, 4, 3
  vs8r.v v16, (sp)
  .seh_save_vreg v16, 8, 7
  .option pop
  .seh_endprologue
  c.nop
  .seh_startepilogue
  .option push
  .option exact
  jalr zero, ra, 0
  .option pop
  .seh_endepilogue_w
  c.nop
  .seh_startepilogue
  ret
  .seh_endepilogue_c
  .seh_endproc

// 5. Special unwind frames: TRAP_FRAME, MACHINE_FRAME, CONTEXT, CLEAR_UNWOUND_TO_CALL,
//    and END_CHAIN referencing parent .pdata RVA.
  .globl special_frames_fn
  .p2align 1
special_frames_fn:
  .seh_proc special_frames_fn
  .seh_trap_frame
  .seh_machine_frame
  .seh_context
  .seh_clear_unwound_to_call
  .seh_endprologue
  c.nop
  .seh_endproc

  .globl chained_fragment_fn
  .p2align 1
chained_fragment_fn:
  .seh_proc chained_fragment_fn
  addi sp, sp, -16
  .seh_stackalloc_c 16
  .seh_end_chain example_b_split_sp
  .seh_endprologue
  c.nop
  .seh_endproc

// ALL: UnwindInformation [
// ALL:   ExceptionTable [
// 1. Example B
// ALL:     RuntimeFunction {
// ALL:       ExceptionData {
// ALL:         Version: 0
// ALL:         ExceptionData: Yes
// ALL:         EpiloguePacked: Yes
// ALL:         EpilogueStartIndex: 7
// ALL:         ByteCodeLength: 20
// ALL:         Prologue [
// ALL:           0xa6fe0100          ; ALLOC_CHKSTK 8160
// ALL:           0xe4                ; NOP
// ALL:           0xe4                ; NOP
// ALL:           0xe4                ; NOP
// ALL:           0x9002              ; ADD_FP 16
// ALL:           0x4003              ; SAVE_REG_C ra, 24
// ALL:           0x4102              ; SAVE_REG_C fp, 16
// ALL:           0x4201              ; SAVE_REG_C s1, 8
// ALL:           0x6000              ; SAVE_FREG_C fs0, 0
// ALL:           0x01                ; ALLOC_S_C 32
// ALL:           0xe8                ; END_RET_C
// ALL:         ]
// ALL:         Epilogue [
// ALL:           0x9002              ; ADD_FP 16
// ALL:           0x4003              ; SAVE_REG_C ra, 24
// ALL:           0x4102              ; SAVE_REG_C fp, 16
// ALL:           0x4201              ; SAVE_REG_C s1, 8
// ALL:           0x6000              ; SAVE_FREG_C fs0, 0
// ALL:           0x01                ; ALLOC_S_C 32
// ALL:           0xe8                ; END_RET_C
// ALL:         ]
// ALL:         ExceptionHandler {
// ALL:           Routine: __CxxFrameHandler4
// ALL:       }
// ALL:     }
// 2. Packed Fragment
// ALL:     RuntimeFunction {
// ALL:       Flag: 2
// ALL:       Fragment: Yes
// ALL:       RegI: 1
// ALL:       RegF: 1
// ALL:       HomedParameters: No
// ALL:       CR: 3 (Chained)
// ALL:       FrameSize: 32
// ALL:     }
// 3. Packed Zicfiss + Homed
// ALL:     RuntimeFunction {
// ALL:       Flag: 1
// ALL:       Fragment: No
// ALL:       RegI: 0
// ALL:       RegF: 0
// ALL:       HomedParameters: Yes
// ALL:       CR: 2 (ChainedZicfiss)
// ALL:       FrameSize: 80
// ALL:     }
// 4. Packed Asymmetric 512 B
// ALL:     RuntimeFunction {
// ALL:       Flag: 1
// ALL:       Fragment: No
// ALL:       RegI: 0
// ALL:       RegF: 0
// ALL:       HomedParameters: No
// ALL:       CR: 1 (SaveRA)
// ALL:       FrameSize: 512
// ALL:     }
// 5. All unpacked opcodes
// ALL:     RuntimeFunction {
// ALL:       ExceptionData {
// ALL:         Version: 0
// ALL:         ExceptionData: No
// ALL:         EpiloguePacked: No
// ALL:         EpilogueScopes: 2
// ALL:         Prologue [
// ALL:           0xadd007            ; SAVE_VREG v16 (LMUL=8), 7 * vlenb
// ALL:           0xad8c03            ; SAVE_VREG v12 (LMUL=4), 3 * vlenb
// ALL:           0xad4a01            ; SAVE_VREG v10 (LMUL=2), 1 * vlenb
// ALL:           0xad0800            ; SAVE_VREG v8 (LMUL=1), 0 * vlenb
// ALL:           0xac02              ; ALLOC_V 2 * vlenb
// ALL:           0x9a00              ; ADD_FP 4096 (w=1)
// ALL:           0xa1                ; SET_FP (addi fp, sp, 0)
// ALL:           0xa4c10002          ; SAVE_REG_FAR fs1, 4096 (w=1)
// ALL:           0xa4060002          ; SAVE_REG_FAR s5, 4096 (w=0)
// ALL:           0xa2                ; SAVE_NEXT_C
// ALL:           0x4402              ; SAVE_REG_C s3, 16
// ALL:           0x7042              ; SAVE_FREG fs0, 528
// ALL:           0xa3                ; SAVE_NEXT
// ALL:           0x5240              ; SAVE_REG s1, 512
// ALL:           0xa5001000          ; ALLOC_L 65536
// ALL:           0x8900              ; ALLOC_M 4096 (w=1)
// ALL:           0x8040              ; ALLOC_M 1024 (w=0)
// ALL:           0x3f                ; ALLOC_S 512
// ALL:           0xa8                ; SSPUSH_RA (sspush ra)
// ALL:           0xaa                ; LPAD
// ALL:           0xe9                ; END_RET
// ALL:         ]
// ALL:         EpilogueScopes [
// ALL:           EpilogueScope {
// ALL:             Opcodes [
// ALL:               0xe9                ; END_RET
// ALL:             ]
// ALL:           }
// ALL:           EpilogueScope {
// ALL:             Opcodes [
// ALL:               0xe8                ; END_RET_C
// ALL:             ]
// ALL:           }
// ALL:         ]
// ALL:       }
// ALL:     }
// 6. Special frames
// ALL:     RuntimeFunction {
// ALL:       ExceptionData {
// ALL:         Prologue [
// ALL:           0xe7                ; CLEAR_UNWOUND_TO_CALL
// ALL:           0xe2                ; CONTEXT
// ALL:           0xe1                ; MACHINE_FRAME
// ALL:           0xe0                ; TRAP_FRAME
// ALL:           0xe5                ; END
// ALL:         ]
// ALL:       }
// ALL:     }
// 7. END_CHAIN
// ALL:     RuntimeFunction {
// ALL:       ExceptionData {
// ALL:         Prologue [
// ALL:           0x00                ; ALLOC_S_C 16
// ALL:           0xe6                ; END_CHAIN
// ALL:         ]
// ALL:         ChainedParent: .pdata (0x0)
// ALL:       }
// ALL:     }
