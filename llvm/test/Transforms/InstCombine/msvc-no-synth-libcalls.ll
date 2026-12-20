; RUN: opt -passes=instcombine -S -mtriple=i386-pc-windows-msvc < %s | FileCheck %s
; RUN: opt -passes=instcombine -S -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s

declare double @pow(double, double)
declare double @llvm.pow.f64(double, double)
declare double @llvm.floor.f64(double)
declare double @llvm.fabs.f64(double)
declare double @llvm.copysign.f64(double, double)
declare i32 @strncmp(ptr, ptr, i64)
declare i32 @strcmp(ptr, ptr)

@.str = private unnamed_addr constant [10 x i8] c"crashdump\00"

; CHECK-LABEL: define double @test_pow2(
; CHECK-NOT: exp2
; CHECK: call double @pow(double 2.000000e+00, double %x)
define double @test_pow2(double %x) {
  %r = call double @pow(double 2.0, double %x)
  ret double %r
}

; CHECK-LABEL: define double @test_pow2_intrinsic(
; CHECK-NOT: exp2
; CHECK: call double @llvm.pow.f64(double 2.000000e+00, double %x)
define double @test_pow2_intrinsic(double %x) {
  %r = call double @llvm.pow.f64(double 2.0, double %x)
  ret double %r
}

; CHECK-LABEL: define i1 @test_floor_cmp(
; CHECK-NOT: llvm.trunc
; CHECK: call double @llvm.floor.f64(double %x)
define i1 @test_floor_cmp(double %x) {
  %f = call double @llvm.floor.f64(double %x)
  %c = fcmp one double %f, %x
  ret i1 %c
}

; CHECK-LABEL: define double @test_copysign_floor_fabs(
; CHECK-NOT: llvm.trunc
; CHECK: call double @llvm.floor.f64(
define double @test_copysign_floor_fabs(double %x) {
  %a = call double @llvm.fabs.f64(double %x)
  %f = call double @llvm.floor.f64(double %a)
  %c = call double @llvm.copysign.f64(double %f, double %x)
  ret double %c
}

; CHECK-LABEL: define i32 @test_strncmp(
; CHECK-NOT: memcmp
; CHECK: call i32 @strncmp(
define i32 @test_strncmp(ptr %s) {
  %r = call i32 @strncmp(ptr %s, ptr @.str, i64 9)
  ret i32 %r
}

; CHECK-LABEL: define i32 @test_strncmp_1(
; CHECK-NOT: memcmp
; CHECK: call i32 @strncmp(
define i32 @test_strncmp_1(ptr %a, ptr %b) {
  %r = call i32 @strncmp(ptr %a, ptr %b, i64 1)
  ret i32 %r
}

; CHECK-LABEL: define i32 @test_strcmp(
; CHECK-NOT: memcmp
; CHECK: call i32 @strcmp(
define i32 @test_strcmp(ptr %s) {
  %r = call i32 @strcmp(ptr %s, ptr @.str)
  ret i32 %r
}
