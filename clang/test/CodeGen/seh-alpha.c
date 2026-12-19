// REQUIRES: alpha-registered-target
//
// RUN: %clang -target alpha64-pc-windows-msvc -fms-extensions -O0 -S \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefix=IR
// RUN: %clang -target alpha64-pc-windows-msvc -fms-extensions -O2 -S \
// RUN:   -o - %s | FileCheck %s --check-prefix=ASM
// RUN: %clang -target alpha64-pc-windows-msvc -fms-extensions -O2 -c \
// RUN:   -o %t.obj %s
// RUN: llvm-readobj --relocations %t.obj | FileCheck %s --check-prefix=OBJ
// RUN: %clang -target alpha64-pc-windows-msvc -fms-extensions -O0 -c \
// RUN:   -o %t.o0.obj %s

// C SEH on NT Alpha: __C_specific_handler's scope tables hold absolute
// addresses, and Windows enters a filter or termination handler with its
// argument in a0, the handler's own address in a1, and the establisher frame
// (the parent's incoming $30, NT's virtual frame pointer) in a2, v0 and t0.
// RtlUnwind enters an __except block with the exception code in v0.

extern void may_fault(void);
extern int inspect_exception(unsigned code, int selector);
extern volatile int sink;

int seh_filter(volatile int *p, int selector) {
  int value = selector + 7;
  __try {
    value += *p;
    may_fault();
  } __except (inspect_exception(__exception_code(), value)) {
    value = -value;
  }
  return value;
}

// IR-LABEL: define dso_local signext i32 @seh_filter(
// IR-SAME: personality ptr @__C_specific_handler
// IR-LABEL: define internal signext i32 @"?filt$0@0@seh_filter@@"(
// IR-SAME: ptr noundef %{{.*}}, ptr noundef %{{.*}}, ptr noundef %[[FP:.*]])
// IR: call ptr @llvm.eh.recoverfp(ptr @seh_filter, ptr %[[FP]])

// The NT unwinder reverse-executes the prologue: $26 is stored there, and the
// frame pointer copy comes after every store.
// ASM-LABEL: seh_filter:
// ASM: .seh_handler __C_specific_handler, @unwind, @except
// ASM: lda $30,-48($30)
// ASM-NEXT: stq $15,0($30)
// ASM-NEXT: stq $26,40($30)
// ASM-NEXT: bis $30,$30,$15
// ASM-NEXT: trapb
// ASM-NEXT: .seh_endprologue
// ASM: .Lseh_filter$frame_escape_0 = -20
// ASM: bsr $26,$may_fault..ng
// The epilogue restores $30 first, reloads $15 last, and deallocates in the
// instruction before the return.
// ASM: bis $15,$15,$30
// ASM-NEXT: ldq $26,40($30)
// ASM-NEXT: ldq $15,0($30)
// ASM-NEXT: lda $30,48($30)
// ASM-NEXT: ret
// ASM: .long (.Llsda_end0-.Llsda_begin0)/32 # Number of call sites
// ASM-NEXT: .long 0 # Alignment padding
// ASM: .quad {{.*}} # LabelEnd
// ASM-NEXT: .quad "?filt$0@0@seh_filter@@" # FilterFunction
// ASM-NEXT: .quad .LBB0_{{[0-9]+}} # ExceptionHandler
// ASM: .Lseh_filter$parent_frame_align_mask = -1

// The filter's establisher frame, rounded down to the parent's frame alignment
// ($parent_frame_align_mask, -1 for a frame that is not realigned), is
// llvm.localaddress.
// ASM-LABEL: "?filt$0@0@seh_filter@@":
// ASM: ldah $0,.Lseh_filter$parent_frame_offset($31) !gprelhigh
// ASM-NEXT: lda $0,.Lseh_filter$parent_frame_offset($0) !gprellow
// ASM-NEXT: ldah $1,.Lseh_filter$parent_frame_align_mask($31) !gprelhigh
// ASM-NEXT: lda $1,.Lseh_filter$parent_frame_align_mask($1) !gprellow
// ASM-NEXT: addq $18,$0,$0
// ASM-NEXT: and $0,$1,$0
// ASM: ldah $1,.Lseh_filter$frame_escape_0($31)
// ASM-NEXT: lda $1,.Lseh_filter$frame_escape_0($1)
// ASM: bsr $26,$inspect_exception..ng

void seh_finally(int n) {
  int local = n + 3;
  __try {
    may_fault();
  } __finally {
    sink = local + __abnormal_termination();
  }
}

// The termination funclet runs on its own frame and points $15 at its
// parent's frame body, from the establisher frame in t0.
// ASM-LABEL: "?dtor${{[0-9]+}}@?0?seh_finally@4HA":
// ASM: lda $30,-16($30)
// ASM-NEXT: stq $15,0($30)
// ASM-NEXT: stq $26,8($30)
// ASM-NEXT: lda $15,-32($1)
// ASM-NEXT: trapb
// ASM-NEXT: .seh_endprologue
// ASM: lda $1,32($15)
// ASM-NOT: bis $15,$15,$30
// ASM: ldq $26,8($30)
// ASM-NEXT: ldq $15,0($30)
// ASM-NEXT: lda $30,16($30)
// ASM-NEXT: ret

int seh_code(void) {
  __try {
    may_fault();
  } __except (1) {
    return __exception_code();
  }
  return 0;
}

// The exception code arrives in v0, which is also the return register.
// Legacy NT 4.0 Alpha __C_specific_handler does not recognize sentinel 1, so
// __except (1) must emit an outlined filter function returning 1.
// IR-LABEL: define dso_local signext i32 @seh_code()
// IR: catchpad within {{.*}} [ptr @"?filt$0@0@seh_code@@"]
// IR-LABEL: define internal signext i32 @"?filt$0@0@seh_code@@"(ptr noundef %{{.*}}, ptr noundef %{{.*}}, ptr noundef %{{.*}})
// IR: ret i32 1
// ASM-LABEL: seh_code:
// ASM: $ehgcr_3_3:
// ASM-NOT: $0
// ASM: br $31,.LBB3_{{[0-9]+}}
// ASM-NOT: # CatchAll
// ASM: .quad "?filt$0@0@seh_code@@" # FilterFunction
// ASM-LABEL: "?filt$0@0@seh_code@@":
// ASM: lda $0,1($31)
// ASM: ret

// The frame-escape offsets are assembler constants, not relocations.
// OBJ: Section {{.*}} .text {
// OBJ-NOT: frame_escape
// OBJ: Section {{.*}} .xdata {
// OBJ: IMAGE_REL_ALPHA_REFQUAD ?filt$0@0@seh_filter@@
// OBJ: IMAGE_REL_ALPHA_REFQUAD ?dtor${{[0-9]+}}@?0?seh_finally@4HA
// OBJ: IMAGE_REL_ALPHA_REFQUAD ?filt$0@0@seh_code@@
// OBJ: Section {{.*}} .pdata {
// OBJ: IMAGE_REL_ALPHA_REFQUAD __C_specific_handler
