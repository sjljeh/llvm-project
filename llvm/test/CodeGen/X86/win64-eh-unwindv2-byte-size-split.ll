; RUN: llc -mtriple=x86_64-pc-windows-msvc -x86-wineh-unwindv2-force-mode=2 -filetype=obj -o - %s | llvm-readobj --unwind - | FileCheck %s

; Verify that X86WinEHUnwindV2 splits chained fragments based on conservative
; emitted byte length (including inline assembly and long multi-byte
; instructions), not only raw instruction count, so EpilogOffset never
; overflows V2's 4095-byte limit.

declare dso_local i32 @early_tail(i32)
declare dso_local void @side_call(i32)

define dso_local i32 @v2_large_inline_asm(i32 %x) uwtable {
entry:
  %cmp = icmp eq i32 %x, 99
  br i1 %cmp, label %early, label %body

early:
  %t = tail call i32 @early_tail(i32 %x)
  ret i32 %t

body:
  call void @side_call(i32 %x)
  call void asm sideeffect ".space 5000", "~{dirflag},~{fpsr},~{flags}"()
  ret i32 %x
}

; CHECK:      RuntimeFunction {
; CHECK-NEXT:   StartAddress: v2_large_inline_asm (0x0)
; CHECK:        Version: 2
; CHECK:      RuntimeFunction {
; CHECK-NEXT:   StartAddress: v2_large_inline_asm +0x
; CHECK:        Version: 2
; CHECK:        ChainInfo (0x4)

@g_arr = external dso_local global [450 x i64], align 16

define dso_local i32 @v2_long_real_instrs(i32 %x) uwtable {
entry:
  %cmp = icmp eq i32 %x, 99
  br i1 %cmp, label %early, label %body

early:
  %t = tail call i32 @early_tail(i32 %x)
  ret i32 %t

body:
  call void @side_call(i32 %x)
  store volatile i64 0, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 0), align 8
  store volatile i64 1, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 1), align 8
  store volatile i64 2, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 2), align 8
  store volatile i64 3, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 3), align 8
  store volatile i64 4, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 4), align 8
  store volatile i64 5, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 5), align 8
  store volatile i64 6, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 6), align 8
  store volatile i64 7, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 7), align 8
  store volatile i64 8, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 8), align 8
  store volatile i64 9, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 9), align 8
  store volatile i64 10, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 10), align 8
  store volatile i64 11, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 11), align 8
  store volatile i64 12, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 12), align 8
  store volatile i64 13, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 13), align 8
  store volatile i64 14, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 14), align 8
  store volatile i64 15, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 15), align 8
  store volatile i64 16, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 16), align 8
  store volatile i64 17, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 17), align 8
  store volatile i64 18, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 18), align 8
  store volatile i64 19, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 19), align 8
  store volatile i64 20, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 20), align 8
  store volatile i64 21, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 21), align 8
  store volatile i64 22, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 22), align 8
  store volatile i64 23, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 23), align 8
  store volatile i64 24, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 24), align 8
  store volatile i64 25, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 25), align 8
  store volatile i64 26, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 26), align 8
  store volatile i64 27, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 27), align 8
  store volatile i64 28, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 28), align 8
  store volatile i64 29, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 29), align 8
  store volatile i64 30, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 30), align 8
  store volatile i64 31, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 31), align 8
  store volatile i64 32, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 32), align 8
  store volatile i64 33, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 33), align 8
  store volatile i64 34, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 34), align 8
  store volatile i64 35, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 35), align 8
  store volatile i64 36, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 36), align 8
  store volatile i64 37, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 37), align 8
  store volatile i64 38, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 38), align 8
  store volatile i64 39, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 39), align 8
  store volatile i64 40, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 40), align 8
  store volatile i64 41, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 41), align 8
  store volatile i64 42, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 42), align 8
  store volatile i64 43, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 43), align 8
  store volatile i64 44, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 44), align 8
  store volatile i64 45, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 45), align 8
  store volatile i64 46, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 46), align 8
  store volatile i64 47, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 47), align 8
  store volatile i64 48, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 48), align 8
  store volatile i64 49, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 49), align 8
  store volatile i64 50, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 50), align 8
  store volatile i64 51, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 51), align 8
  store volatile i64 52, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 52), align 8
  store volatile i64 53, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 53), align 8
  store volatile i64 54, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 54), align 8
  store volatile i64 55, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 55), align 8
  store volatile i64 56, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 56), align 8
  store volatile i64 57, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 57), align 8
  store volatile i64 58, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 58), align 8
  store volatile i64 59, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 59), align 8
  store volatile i64 60, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 60), align 8
  store volatile i64 61, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 61), align 8
  store volatile i64 62, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 62), align 8
  store volatile i64 63, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 63), align 8
  store volatile i64 64, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 64), align 8
  store volatile i64 65, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 65), align 8
  store volatile i64 66, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 66), align 8
  store volatile i64 67, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 67), align 8
  store volatile i64 68, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 68), align 8
  store volatile i64 69, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 69), align 8
  store volatile i64 70, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 70), align 8
  store volatile i64 71, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 71), align 8
  store volatile i64 72, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 72), align 8
  store volatile i64 73, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 73), align 8
  store volatile i64 74, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 74), align 8
  store volatile i64 75, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 75), align 8
  store volatile i64 76, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 76), align 8
  store volatile i64 77, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 77), align 8
  store volatile i64 78, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 78), align 8
  store volatile i64 79, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 79), align 8
  store volatile i64 80, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 80), align 8
  store volatile i64 81, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 81), align 8
  store volatile i64 82, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 82), align 8
  store volatile i64 83, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 83), align 8
  store volatile i64 84, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 84), align 8
  store volatile i64 85, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 85), align 8
  store volatile i64 86, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 86), align 8
  store volatile i64 87, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 87), align 8
  store volatile i64 88, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 88), align 8
  store volatile i64 89, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 89), align 8
  store volatile i64 90, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 90), align 8
  store volatile i64 91, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 91), align 8
  store volatile i64 92, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 92), align 8
  store volatile i64 93, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 93), align 8
  store volatile i64 94, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 94), align 8
  store volatile i64 95, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 95), align 8
  store volatile i64 96, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 96), align 8
  store volatile i64 97, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 97), align 8
  store volatile i64 98, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 98), align 8
  store volatile i64 99, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 99), align 8
  store volatile i64 100, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 100), align 8
  store volatile i64 101, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 101), align 8
  store volatile i64 102, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 102), align 8
  store volatile i64 103, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 103), align 8
  store volatile i64 104, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 104), align 8
  store volatile i64 105, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 105), align 8
  store volatile i64 106, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 106), align 8
  store volatile i64 107, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 107), align 8
  store volatile i64 108, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 108), align 8
  store volatile i64 109, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 109), align 8
  store volatile i64 110, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 110), align 8
  store volatile i64 111, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 111), align 8
  store volatile i64 112, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 112), align 8
  store volatile i64 113, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 113), align 8
  store volatile i64 114, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 114), align 8
  store volatile i64 115, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 115), align 8
  store volatile i64 116, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 116), align 8
  store volatile i64 117, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 117), align 8
  store volatile i64 118, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 118), align 8
  store volatile i64 119, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 119), align 8
  store volatile i64 120, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 120), align 8
  store volatile i64 121, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 121), align 8
  store volatile i64 122, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 122), align 8
  store volatile i64 123, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 123), align 8
  store volatile i64 124, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 124), align 8
  store volatile i64 125, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 125), align 8
  store volatile i64 126, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 126), align 8
  store volatile i64 127, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 127), align 8
  store volatile i64 128, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 128), align 8
  store volatile i64 129, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 129), align 8
  store volatile i64 130, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 130), align 8
  store volatile i64 131, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 131), align 8
  store volatile i64 132, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 132), align 8
  store volatile i64 133, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 133), align 8
  store volatile i64 134, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 134), align 8
  store volatile i64 135, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 135), align 8
  store volatile i64 136, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 136), align 8
  store volatile i64 137, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 137), align 8
  store volatile i64 138, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 138), align 8
  store volatile i64 139, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 139), align 8
  store volatile i64 140, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 140), align 8
  store volatile i64 141, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 141), align 8
  store volatile i64 142, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 142), align 8
  store volatile i64 143, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 143), align 8
  store volatile i64 144, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 144), align 8
  store volatile i64 145, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 145), align 8
  store volatile i64 146, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 146), align 8
  store volatile i64 147, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 147), align 8
  store volatile i64 148, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 148), align 8
  store volatile i64 149, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 149), align 8
  store volatile i64 150, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 150), align 8
  store volatile i64 151, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 151), align 8
  store volatile i64 152, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 152), align 8
  store volatile i64 153, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 153), align 8
  store volatile i64 154, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 154), align 8
  store volatile i64 155, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 155), align 8
  store volatile i64 156, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 156), align 8
  store volatile i64 157, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 157), align 8
  store volatile i64 158, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 158), align 8
  store volatile i64 159, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 159), align 8
  store volatile i64 160, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 160), align 8
  store volatile i64 161, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 161), align 8
  store volatile i64 162, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 162), align 8
  store volatile i64 163, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 163), align 8
  store volatile i64 164, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 164), align 8
  store volatile i64 165, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 165), align 8
  store volatile i64 166, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 166), align 8
  store volatile i64 167, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 167), align 8
  store volatile i64 168, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 168), align 8
  store volatile i64 169, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 169), align 8
  store volatile i64 170, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 170), align 8
  store volatile i64 171, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 171), align 8
  store volatile i64 172, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 172), align 8
  store volatile i64 173, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 173), align 8
  store volatile i64 174, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 174), align 8
  store volatile i64 175, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 175), align 8
  store volatile i64 176, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 176), align 8
  store volatile i64 177, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 177), align 8
  store volatile i64 178, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 178), align 8
  store volatile i64 179, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 179), align 8
  store volatile i64 180, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 180), align 8
  store volatile i64 181, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 181), align 8
  store volatile i64 182, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 182), align 8
  store volatile i64 183, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 183), align 8
  store volatile i64 184, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 184), align 8
  store volatile i64 185, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 185), align 8
  store volatile i64 186, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 186), align 8
  store volatile i64 187, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 187), align 8
  store volatile i64 188, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 188), align 8
  store volatile i64 189, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 189), align 8
  store volatile i64 190, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 190), align 8
  store volatile i64 191, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 191), align 8
  store volatile i64 192, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 192), align 8
  store volatile i64 193, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 193), align 8
  store volatile i64 194, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 194), align 8
  store volatile i64 195, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 195), align 8
  store volatile i64 196, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 196), align 8
  store volatile i64 197, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 197), align 8
  store volatile i64 198, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 198), align 8
  store volatile i64 199, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 199), align 8
  store volatile i64 200, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 200), align 8
  store volatile i64 201, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 201), align 8
  store volatile i64 202, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 202), align 8
  store volatile i64 203, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 203), align 8
  store volatile i64 204, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 204), align 8
  store volatile i64 205, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 205), align 8
  store volatile i64 206, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 206), align 8
  store volatile i64 207, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 207), align 8
  store volatile i64 208, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 208), align 8
  store volatile i64 209, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 209), align 8
  store volatile i64 210, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 210), align 8
  store volatile i64 211, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 211), align 8
  store volatile i64 212, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 212), align 8
  store volatile i64 213, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 213), align 8
  store volatile i64 214, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 214), align 8
  store volatile i64 215, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 215), align 8
  store volatile i64 216, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 216), align 8
  store volatile i64 217, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 217), align 8
  store volatile i64 218, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 218), align 8
  store volatile i64 219, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 219), align 8
  store volatile i64 220, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 220), align 8
  store volatile i64 221, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 221), align 8
  store volatile i64 222, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 222), align 8
  store volatile i64 223, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 223), align 8
  store volatile i64 224, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 224), align 8
  store volatile i64 225, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 225), align 8
  store volatile i64 226, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 226), align 8
  store volatile i64 227, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 227), align 8
  store volatile i64 228, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 228), align 8
  store volatile i64 229, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 229), align 8
  store volatile i64 230, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 230), align 8
  store volatile i64 231, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 231), align 8
  store volatile i64 232, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 232), align 8
  store volatile i64 233, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 233), align 8
  store volatile i64 234, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 234), align 8
  store volatile i64 235, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 235), align 8
  store volatile i64 236, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 236), align 8
  store volatile i64 237, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 237), align 8
  store volatile i64 238, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 238), align 8
  store volatile i64 239, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 239), align 8
  store volatile i64 240, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 240), align 8
  store volatile i64 241, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 241), align 8
  store volatile i64 242, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 242), align 8
  store volatile i64 243, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 243), align 8
  store volatile i64 244, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 244), align 8
  store volatile i64 245, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 245), align 8
  store volatile i64 246, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 246), align 8
  store volatile i64 247, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 247), align 8
  store volatile i64 248, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 248), align 8
  store volatile i64 249, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 249), align 8
  store volatile i64 250, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 250), align 8
  store volatile i64 251, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 251), align 8
  store volatile i64 252, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 252), align 8
  store volatile i64 253, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 253), align 8
  store volatile i64 254, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 254), align 8
  store volatile i64 255, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 255), align 8
  store volatile i64 256, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 256), align 8
  store volatile i64 257, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 257), align 8
  store volatile i64 258, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 258), align 8
  store volatile i64 259, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 259), align 8
  store volatile i64 260, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 260), align 8
  store volatile i64 261, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 261), align 8
  store volatile i64 262, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 262), align 8
  store volatile i64 263, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 263), align 8
  store volatile i64 264, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 264), align 8
  store volatile i64 265, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 265), align 8
  store volatile i64 266, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 266), align 8
  store volatile i64 267, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 267), align 8
  store volatile i64 268, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 268), align 8
  store volatile i64 269, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 269), align 8
  store volatile i64 270, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 270), align 8
  store volatile i64 271, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 271), align 8
  store volatile i64 272, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 272), align 8
  store volatile i64 273, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 273), align 8
  store volatile i64 274, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 274), align 8
  store volatile i64 275, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 275), align 8
  store volatile i64 276, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 276), align 8
  store volatile i64 277, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 277), align 8
  store volatile i64 278, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 278), align 8
  store volatile i64 279, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 279), align 8
  store volatile i64 280, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 280), align 8
  store volatile i64 281, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 281), align 8
  store volatile i64 282, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 282), align 8
  store volatile i64 283, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 283), align 8
  store volatile i64 284, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 284), align 8
  store volatile i64 285, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 285), align 8
  store volatile i64 286, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 286), align 8
  store volatile i64 287, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 287), align 8
  store volatile i64 288, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 288), align 8
  store volatile i64 289, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 289), align 8
  store volatile i64 290, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 290), align 8
  store volatile i64 291, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 291), align 8
  store volatile i64 292, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 292), align 8
  store volatile i64 293, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 293), align 8
  store volatile i64 294, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 294), align 8
  store volatile i64 295, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 295), align 8
  store volatile i64 296, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 296), align 8
  store volatile i64 297, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 297), align 8
  store volatile i64 298, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 298), align 8
  store volatile i64 299, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 299), align 8
  store volatile i64 300, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 300), align 8
  store volatile i64 301, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 301), align 8
  store volatile i64 302, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 302), align 8
  store volatile i64 303, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 303), align 8
  store volatile i64 304, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 304), align 8
  store volatile i64 305, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 305), align 8
  store volatile i64 306, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 306), align 8
  store volatile i64 307, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 307), align 8
  store volatile i64 308, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 308), align 8
  store volatile i64 309, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 309), align 8
  store volatile i64 310, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 310), align 8
  store volatile i64 311, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 311), align 8
  store volatile i64 312, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 312), align 8
  store volatile i64 313, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 313), align 8
  store volatile i64 314, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 314), align 8
  store volatile i64 315, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 315), align 8
  store volatile i64 316, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 316), align 8
  store volatile i64 317, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 317), align 8
  store volatile i64 318, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 318), align 8
  store volatile i64 319, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 319), align 8
  store volatile i64 320, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 320), align 8
  store volatile i64 321, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 321), align 8
  store volatile i64 322, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 322), align 8
  store volatile i64 323, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 323), align 8
  store volatile i64 324, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 324), align 8
  store volatile i64 325, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 325), align 8
  store volatile i64 326, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 326), align 8
  store volatile i64 327, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 327), align 8
  store volatile i64 328, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 328), align 8
  store volatile i64 329, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 329), align 8
  store volatile i64 330, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 330), align 8
  store volatile i64 331, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 331), align 8
  store volatile i64 332, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 332), align 8
  store volatile i64 333, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 333), align 8
  store volatile i64 334, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 334), align 8
  store volatile i64 335, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 335), align 8
  store volatile i64 336, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 336), align 8
  store volatile i64 337, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 337), align 8
  store volatile i64 338, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 338), align 8
  store volatile i64 339, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 339), align 8
  store volatile i64 340, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 340), align 8
  store volatile i64 341, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 341), align 8
  store volatile i64 342, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 342), align 8
  store volatile i64 343, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 343), align 8
  store volatile i64 344, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 344), align 8
  store volatile i64 345, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 345), align 8
  store volatile i64 346, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 346), align 8
  store volatile i64 347, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 347), align 8
  store volatile i64 348, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 348), align 8
  store volatile i64 349, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 349), align 8
  store volatile i64 350, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 350), align 8
  store volatile i64 351, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 351), align 8
  store volatile i64 352, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 352), align 8
  store volatile i64 353, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 353), align 8
  store volatile i64 354, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 354), align 8
  store volatile i64 355, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 355), align 8
  store volatile i64 356, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 356), align 8
  store volatile i64 357, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 357), align 8
  store volatile i64 358, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 358), align 8
  store volatile i64 359, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 359), align 8
  store volatile i64 360, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 360), align 8
  store volatile i64 361, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 361), align 8
  store volatile i64 362, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 362), align 8
  store volatile i64 363, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 363), align 8
  store volatile i64 364, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 364), align 8
  store volatile i64 365, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 365), align 8
  store volatile i64 366, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 366), align 8
  store volatile i64 367, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 367), align 8
  store volatile i64 368, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 368), align 8
  store volatile i64 369, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 369), align 8
  store volatile i64 370, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 370), align 8
  store volatile i64 371, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 371), align 8
  store volatile i64 372, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 372), align 8
  store volatile i64 373, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 373), align 8
  store volatile i64 374, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 374), align 8
  store volatile i64 375, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 375), align 8
  store volatile i64 376, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 376), align 8
  store volatile i64 377, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 377), align 8
  store volatile i64 378, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 378), align 8
  store volatile i64 379, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 379), align 8
  store volatile i64 380, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 380), align 8
  store volatile i64 381, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 381), align 8
  store volatile i64 382, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 382), align 8
  store volatile i64 383, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 383), align 8
  store volatile i64 384, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 384), align 8
  store volatile i64 385, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 385), align 8
  store volatile i64 386, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 386), align 8
  store volatile i64 387, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 387), align 8
  store volatile i64 388, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 388), align 8
  store volatile i64 389, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 389), align 8
  store volatile i64 390, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 390), align 8
  store volatile i64 391, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 391), align 8
  store volatile i64 392, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 392), align 8
  store volatile i64 393, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 393), align 8
  store volatile i64 394, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 394), align 8
  store volatile i64 395, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 395), align 8
  store volatile i64 396, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 396), align 8
  store volatile i64 397, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 397), align 8
  store volatile i64 398, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 398), align 8
  store volatile i64 399, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 399), align 8
  store volatile i64 400, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 400), align 8
  store volatile i64 401, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 401), align 8
  store volatile i64 402, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 402), align 8
  store volatile i64 403, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 403), align 8
  store volatile i64 404, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 404), align 8
  store volatile i64 405, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 405), align 8
  store volatile i64 406, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 406), align 8
  store volatile i64 407, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 407), align 8
  store volatile i64 408, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 408), align 8
  store volatile i64 409, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 409), align 8
  store volatile i64 410, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 410), align 8
  store volatile i64 411, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 411), align 8
  store volatile i64 412, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 412), align 8
  store volatile i64 413, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 413), align 8
  store volatile i64 414, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 414), align 8
  store volatile i64 415, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 415), align 8
  store volatile i64 416, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 416), align 8
  store volatile i64 417, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 417), align 8
  store volatile i64 418, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 418), align 8
  store volatile i64 419, ptr getelementptr inbounds ([450 x i64], ptr @g_arr, i64 0, i64 419), align 8
  ret i32 %x
}

; CHECK:      RuntimeFunction {
; CHECK-NEXT:   StartAddress: v2_long_real_instrs (
; CHECK:        Version: 2
; CHECK:      RuntimeFunction {
; CHECK-NEXT:   StartAddress: v2_long_real_instrs +0x
; CHECK:        Version: 2
; CHECK:        ChainInfo (0x4)
