// RUN: %clang -target alpha64-pc-windows-msvc -fexceptions -fcxx-exceptions -S %s -o - | FileCheck %s --check-prefix=ASM
// RUN: %clang -target alpha64-pc-windows-msvc -fexceptions -fcxx-exceptions -c %s -o %t.obj
// RUN: llvm-readobj --sections --relocations --symbols %t.obj | FileCheck %s --check-prefix=OBJ
// RUN: %clang -target alpha64-pc-windows-msvc -fexceptions -fcxx-exceptions -S %s -o %t.s
// RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %t.s -o %t.roundtrip.obj
// RUN: llvm-readobj --file-headers --sections --relocations %t.roundtrip.obj | FileCheck %s --check-prefix=ROUNDTRIP
// RUN: %clang -target alpha64-pc-windows-msvc -O2 -fexceptions -fcxx-exceptions -S %s -o %t.o2.s
// RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %t.o2.s -o %t.o2.obj

extern void may_throw();

int alpha_try_catch() {
  try {
    may_throw();
    return 0;
  } catch (...) {
    return 1;
  }
}

// The NT Alpha C++ runtime (_CxxFrameHandler) reads the EH state from
// the { ULONG State; PVOID Rfp; } EH context record at EstablisherFrame +
// FuncInfo.EHContextDelta and calls funclets with Rfp in $1.

// ASM-LABEL: "?alpha_try_catch@@YAHXZ":
// ASM: .seh_proc "?alpha_try_catch@@YAHXZ"
// ASM: .seh_handler _CxxFrameHandler, @unwind, @except
// ASM: lda $30,-48($30)
// ASM-NEXT: stq $15,0($30)
// ASM-NEXT: stq $26,40($30)
// ASM-NEXT: bis $30,$30,$15
// ASM-NEXT: trapb
// ASM-NEXT: .seh_endprologue
// Rfp (64-bit), then state -1 on entry and state 0 for the try.
// ASM-NEXT: stq $15,32($15)
// ASM-NEXT: lda $0,-1($31)
// ASM-NEXT: zapnot $0,15,$0
// ASM-NEXT: lda $1,24($15)
// ASM-NEXT: stl $0,0($1)
// ASM-NEXT: bis $31,$31,$0
// ASM-NEXT: stl $0,0($1)
// ASM: bsr $26,$"?may_throw@@YAXXZ"..ng
// ASM: lda $1,20($15)
// ASM: $ehgcr_0_3:
// ASM: .seh_handlerdata
// ASM: "$cppxdata$?alpha_try_catch@@YAHXZ":
// ASM-NEXT: .long 429065504 # MagicNumber
// ASM-NEXT: .long 2 # MaxState
// ASM-NEXT: .quad "$stateUnwindMap$?alpha_try_catch@@YAHXZ" # UnwindMap
// ASM-NEXT: .long 1 # NumTryBlocks
// ASM-NEXT: .quad "$tryMap$?alpha_try_catch@@YAHXZ" # TryBlockMap
// ASM-NEXT: .long -24 # EHContextDelta
// ASM-NEXT: .long 0 # IPMapEntries
// ASM-NEXT: .quad 0 # IPToStateXData
// ASM: "$tryMap$?alpha_try_catch@@YAHXZ":
// ASM-NEXT: .long 0 # TryLow
// ASM-NEXT: .long 0 # TryHigh
// ASM-NEXT: .long 1 # NumCatches
// ASM-NEXT: .quad "$handlerMap$0$?alpha_try_catch@@YAHXZ" # HandlerArray
// ASM: .quad "?catch$1@?0??alpha_try_catch@@YAHXZ@4HA" # Handler
// ASM: .seh_endproc
// The catch has no handler of its own. It addresses the parent's frame
// through $15 = Rfp and exits via __CxxEHGoto(Target, TargetState, RealFP).
// ASM: "?catch$1@?0??alpha_try_catch@@YAHXZ@4HA":
// ASM-NEXT: .seh_proc "?catch$1@?0??alpha_try_catch@@YAHXZ@4HA"
// ASM-NOT: .seh_handler
// ASM: lda $30,-16($30)
// ASM-NEXT: stq $15,0($30)
// ASM-NEXT: stq $26,8($30)
// ASM-NEXT: bis $1,$1,$15
// ASM-NEXT: trapb
// ASM-NEXT: .seh_endprologue
// ASM:      lda $1,20($15)
// ASM:      lda $0,1($31)
// ASM:      stl $0,0($1)
// ASM-DAG:  lda $16,$ehgcr_0_3($31) !refq3
// ASM-DAG:  sll $16,32,$16
// ASM-DAG:  ldah $16,$ehgcr_0_3($16) !refq2
// ASM-DAG:  lda $16,$ehgcr_0_3($16) !refq1
// ASM-DAG:  lda $17,-1($31)
// ASM-DAG:  bis $31,$15,$18
// ASM:      bsr $26,$__CxxEHGoto..ng
// ASM: .seh_endproc

// OBJ: Name: .xdata
// OBJ: RawDataSize: 0x70
// OBJ: Name: .pdata
// OBJ: RawDataSize: 0x50
// OBJ: IMAGE_REL_ALPHA_REFQ3 $ehgcr_0_3
// OBJ-NEXT: IMAGE_REL_ALPHA_PAIR
// OBJ-NEXT: IMAGE_REL_ALPHA_REFQ2 $ehgcr_0_3
// OBJ-NEXT: IMAGE_REL_ALPHA_PAIR
// OBJ-NEXT: IMAGE_REL_ALPHA_REFQ1 $ehgcr_0_3
// OBJ: Section (4) .xdata
// OBJ: IMAGE_REL_ALPHA_REFQUAD ?catch$1@?0??alpha_try_catch@@YAHXZ@4HA
// Only the parent's 40-byte .pdata record has a handler; .pdata points straight
// at FuncInfo. The catch funclet's record (at 0x28) leaves both qwords zero.
// OBJ: Section (6) .pdata {
// OBJ-NEXT: 0x0 IMAGE_REL_ALPHA_REFQUAD .text
// OBJ-NEXT: 0x8 IMAGE_REL_ALPHA_REFQUAD .text
// OBJ-NEXT: 0x10 IMAGE_REL_ALPHA_REFQUAD _CxxFrameHandler
// OBJ-NEXT: 0x18 IMAGE_REL_ALPHA_REFQUAD $cppxdata$?alpha_try_catch@@YAHXZ
// OBJ-NEXT: 0x20 IMAGE_REL_ALPHA_REFQUAD .text
// OBJ-NEXT: 0x28 IMAGE_REL_ALPHA_REFQUAD .text
// OBJ-NEXT: 0x30 IMAGE_REL_ALPHA_REFQUAD .text
// OBJ-NEXT: 0x48 IMAGE_REL_ALPHA_REFQUAD .text
// OBJ-NEXT: }
// OBJ: Name: $ehgcr_0_3
// OBJ: Section: .text (1)
// OBJ: Name: ?catch$1@?0??alpha_try_catch@@YAHXZ@4HA
// OBJ: Section: .text (1)

// ROUNDTRIP: Format: COFF-Alpha64
// ROUNDTRIP: AddressSize: 64bit
// ROUNDTRIP: Name: .xdata
// ROUNDTRIP: Name: .pdata
// ROUNDTRIP: IMAGE_REL_ALPHA_BRADDR ?may_throw@@YAXXZ
// ROUNDTRIP: IMAGE_REL_ALPHA_REFQ3 $ehgcr_0_3
// ROUNDTRIP-NEXT: IMAGE_REL_ALPHA_PAIR
// ROUNDTRIP-NEXT: IMAGE_REL_ALPHA_REFQ2 $ehgcr_0_3
// ROUNDTRIP-NEXT: IMAGE_REL_ALPHA_PAIR
// ROUNDTRIP-NEXT: IMAGE_REL_ALPHA_REFQ1 $ehgcr_0_3
// ROUNDTRIP: Section (4) .xdata
// ROUNDTRIP: Section (6) .pdata
// ROUNDTRIP: IMAGE_REL_ALPHA_REFQUAD _CxxFrameHandler
