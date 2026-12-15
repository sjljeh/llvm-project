// RUN: split-file %s %t
// RUN: %clang_cc1 -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:         -triple thumbv7-windows-msvc -I %t -Oz -emit-llvm \
// RUN:         -Werror=implicit-function-declaration %t/test.c -o - | FileCheck %s

//--- setjmp.h
typedef int jmp_buf[16];
//--- stddef.h
typedef __SIZE_TYPE__ size_t;
//--- test.c
#include <intrin.h>

unsigned short test_bswap16(unsigned short x) {
  return _byteswap_ushort(x);
}
// CHECK-LABEL: define dso_local arm_aapcs_vfpcc noundef zeroext i16 @test_bswap16(
// CHECK:         call i16 @llvm.bswap.i16(

unsigned long test_bswap32(unsigned long x) {
  return _byteswap_ulong(x);
}
// CHECK-LABEL: define dso_local arm_aapcs_vfpcc noundef i32 @test_bswap32(
// CHECK:         call i32 @llvm.bswap.i32(

unsigned __int64 test_bswap64(unsigned __int64 x) {
  return _byteswap_uint64(x);
}
// CHECK-LABEL: define dso_local arm_aapcs_vfpcc noundef i64 @test_bswap64(
// CHECK:         call i64 @llvm.bswap.i64(
