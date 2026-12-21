// RUN: %clang_cc1 -Werror -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=17.00 \
// RUN:         -triple i686--windows -Oz -emit-llvm %s -o - \
// RUN:         | FileCheck %s -check-prefix=CHECK -check-prefix=CHECK-I386
// RUN: %clang_cc1 -Werror -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=17.00 \
// RUN:         -triple x86_64--windows -Oz -emit-llvm %s -o - \
// RUN:         | FileCheck %s --check-prefix=CHECK --check-prefix=CHECK-X64

#include <intrin.h>

#if defined(__i386__)
char test__readfsbyte(unsigned long Offset) {
  return __readfsbyte(++Offset);
}
// CHECK-I386-LABEL: define dso_local i8 @test__readfsbyte(i32 noundef %Offset)
// CHECK-I386:   %inc = add i32 %Offset, 1
// CHECK-I386:   [[PTR:%[0-9]+]] = inttoptr i32 %inc to ptr addrspace(257)
// CHECK-I386:   [[VALUE:%[0-9]+]] = load volatile i8, ptr addrspace(257) [[PTR]], align 1
// CHECK-I386:   ret i8 [[VALUE:%[0-9]+]]

short test__readfsword(unsigned long Offset) {
  return __readfsword(++Offset);
}
// CHECK-I386-LABEL: define dso_local i16 @test__readfsword(i32 noundef %Offset)
// CHECK-I386:   %inc = add i32 %Offset, 1
// CHECK-I386:   [[PTR:%[0-9]+]] = inttoptr i32 %inc to ptr addrspace(257)
// CHECK-I386:   [[VALUE:%[0-9]+]] = load volatile i16, ptr addrspace(257) [[PTR]], align 2
// CHECK-I386:   ret i16 [[VALUE:%[0-9]+]]

long test__readfsdword(unsigned long Offset) {
  return __readfsdword(++Offset);
}
// CHECK-I386-LABEL: define dso_local i32 @test__readfsdword(i32 noundef %Offset)
// CHECK-I386:   %inc = add i32 %Offset, 1
// CHECK-I386:   [[PTR:%[0-9]+]] = inttoptr i32 %inc to ptr addrspace(257)
// CHECK-I386:   [[VALUE:%[0-9]+]] = load volatile i32, ptr addrspace(257) [[PTR]], align 4
// CHECK-I386:   ret i32 [[VALUE:%[0-9]+]]

long long test__readfsqword(unsigned long Offset) {
  return __readfsqword(++Offset);
}
// CHECK-I386-LABEL: define dso_local i64 @test__readfsqword(i32 noundef %Offset)
// CHECK-I386:   %inc = add i32 %Offset, 1
// CHECK-I386:   [[PTR:%[0-9]+]] = inttoptr i32 %inc to ptr addrspace(257)
// CHECK-I386:   [[VALUE:%[0-9]+]] = load volatile i64, ptr addrspace(257) [[PTR]], align 8
// CHECK-I386:   ret i64 [[VALUE:%[0-9]+]]

void test__writefsbyte(unsigned long Offset, unsigned char Data) {
  __writefsbyte(Offset, Data);
}
// CHECK-I386-LABEL: define dso_local void @test__writefsbyte
// CHECK-I386:   [[PTR:%[0-9]+]] = inttoptr i32 %Offset to ptr addrspace(257)
// CHECK-I386:   store volatile i8 %Data, ptr addrspace(257) [[PTR]], align 1

void test__writefsword(unsigned long Offset, unsigned short Data) {
  __writefsword(Offset, Data);
}
// CHECK-I386-LABEL: define dso_local void @test__writefsword
// CHECK-I386:   [[PTR:%[0-9]+]] = inttoptr i32 %Offset to ptr addrspace(257)
// CHECK-I386:   store volatile i16 %Data, ptr addrspace(257) [[PTR]], align 2

void test__writefsdword(unsigned long Offset, unsigned long Data) {
  __writefsdword(Offset, Data);
}
// CHECK-I386-LABEL: define dso_local void @test__writefsdword
// CHECK-I386:   [[PTR:%[0-9]+]] = inttoptr i32 %Offset to ptr addrspace(257)
// CHECK-I386:   store volatile i32 %Data, ptr addrspace(257) [[PTR]], align 4

void test__writefsqword(unsigned long Offset, unsigned long long Data) {
  __writefsqword(Offset, Data);
}
// CHECK-I386-LABEL: define dso_local void @test__writefsqword
// CHECK-I386:   [[PTR:%[0-9]+]] = inttoptr i32 %Offset to ptr addrspace(257)
// CHECK-I386:   store volatile i64 %Data, ptr addrspace(257) [[PTR]], align 8

void test__incfsbyte(unsigned long Offset) {
  __incfsbyte(Offset);
}
// CHECK-I386-LABEL: define dso_local void @test__incfsbyte(i32 noundef %Offset)
// CHECK-I386:   tail call void asm sideeffect "incb %fs:($0)", "r,~{memory},~{dirflag},~{fpsr},~{flags}"(i32 %Offset)

void test__incfsword(unsigned long Offset) {
  __incfsword(Offset);
}
// CHECK-I386-LABEL: define dso_local void @test__incfsword(i32 noundef %Offset)
// CHECK-I386:   tail call void asm sideeffect "incw %fs:($0)", "r,~{memory},~{dirflag},~{fpsr},~{flags}"(i32 %Offset)

void test__incfsdword(unsigned long Offset) {
  __incfsdword(Offset);
}
// CHECK-I386-LABEL: define dso_local void @test__incfsdword(i32 noundef %Offset)
// CHECK-I386:   tail call void asm sideeffect "incl %fs:($0)", "r,~{memory},~{dirflag},~{fpsr},~{flags}"(i32 %Offset)

void test__addfsbyte(unsigned long Offset, unsigned char Data) {
  __addfsbyte(Offset, Data);
}
// CHECK-I386-LABEL: define dso_local void @test__addfsbyte(i32 noundef %Offset, i8 noundef %Data)
// CHECK-I386:   tail call void asm sideeffect "addb ${1:b}, %fs:($0)", "r,q,~{memory},~{dirflag},~{fpsr},~{flags}"(i32 %Offset, i8 %Data)

void test__addfsword(unsigned long Offset, unsigned short Data) {
  __addfsword(Offset, Data);
}
// CHECK-I386-LABEL: define dso_local void @test__addfsword(i32 noundef %Offset, i16 noundef %Data)
// CHECK-I386:   tail call void asm sideeffect "addw ${1:w}, %fs:($0)", "r,r,~{memory},~{dirflag},~{fpsr},~{flags}"(i32 %Offset, i16 %Data)

void test__addfsdword(unsigned long Offset, unsigned long Data) {
  __addfsdword(Offset, Data);
}
// CHECK-I386-LABEL: define dso_local void @test__addfsdword(i32 noundef %Offset, i32 noundef %Data)
// CHECK-I386:   tail call void asm sideeffect "addl ${1:k}, %fs:($0)", "r,r,~{memory},~{dirflag},~{fpsr},~{flags}"(i32 %Offset, i32 %Data)
#endif

void test__nop(void) {
  __nop();
}
// CHECK-LABEL: define dso_local void @test__nop
// CHECK:   call void asm sideeffect "nop", ""()

__int64 test__emul(int a, int b) {
  return __emul(a, b);
}
// CHECK-LABEL: define dso_local range(i64 -4611686016279904256, 4611686018427387905) i64 @test__emul(i32 noundef %a, i32 noundef %b)
// CHECK: [[X:%[0-9]+]] = sext i32 %a to i64
// CHECK: [[Y:%[0-9]+]] = sext i32 %b to i64
// CHECK: [[RES:%[0-9]+]] = mul nsw i64 [[Y]], [[X]]
// CHECK: ret i64 [[RES]]

unsigned __int64 test__emulu(unsigned int a, unsigned int b) {
  return __emulu(a, b);
}
// CHECK-LABEL: define dso_local range(i64 0, -8589934590) i64 @test__emulu(i32 noundef %a, i32 noundef %b)
// CHECK: [[X:%[0-9]+]] = zext i32 %a to i64
// CHECK: [[Y:%[0-9]+]] = zext i32 %b to i64
// CHECK: [[RES:%[0-9]+]] = mul nuw i64 [[Y]], [[X]]
// CHECK: ret i64 [[RES]]


unsigned char test_inbyte(unsigned short port) {
  return __inbyte(port);
}
// CHECK-LABEL: i8 @test_inbyte(i16 noundef
// CHECK-SAME:  [[PORT:%.*]])
// CHECK:       [[TMP0:%.*]] = tail call i8 asm sideeffect "inb ${1:w}, ${0:b}", "={ax},N{dx},~{memory},~{dirflag},~{fpsr},~{flags}"(i16 [[PORT]])
// CHECK-NEXT:  ret i8 [[TMP0]]

unsigned short test_inword(unsigned short port) {
  return __inword(port);
}
// CHECK-LABEL: i16 @test_inword(i16 noundef
// CHECK-SAME:  [[PORT:%.*]])
// CHECK:       [[TMP0:%.*]] = tail call i16 asm sideeffect "inw ${1:w}, ${0:w}", "={ax},N{dx},~{memory},~{dirflag},~{fpsr},~{flags}"(i16 [[PORT]])
// CHECK-NEXT:  ret i16 [[TMP0]]

unsigned long test_indword(unsigned short port) {
  return __indword(port);
}
// CHECK-LABEL: i32 @test_indword(i16 noundef
// CHECK-SAME:  [[PORT:%.*]])
// CHECK:       [[TMP0:%.*]] = tail call i32 asm sideeffect "inl ${1:w}, ${0:k}", "={ax},N{dx},~{memory},~{dirflag},~{fpsr},~{flags}"(i16 [[PORT]])
// CHECK-NEXT:  ret i32 [[TMP0]]

void test_outbyte(unsigned short port, unsigned char data) {
    return __outbyte(port, data);
}
// CHECK-LABEL: void @test_outbyte(
// CHECK-SAME:  [[PORT:%.*]],
// CHECK-SAME:  [[DATA:%.*]])
// CHECK:       tail call void asm sideeffect "outb ${0:b}, ${1:w}", "{ax},N{dx},~{memory},~{dirflag},~{fpsr},~{flags}"(i8 [[DATA]], i16 [[PORT]])

void test_outword(unsigned short port, unsigned short data) {
    return __outword(port, data);
}
// CHECK-LABEL: void @test_outword(
// CHECK-SAME:  [[PORT:%.*]],
// CHECK-SAME:  [[DATA:%.*]])
// CHECK:       tail call void asm sideeffect "outw ${0:w}, ${1:w}", "{ax},N{dx},~{memory},~{dirflag},~{fpsr},~{flags}"(i16 [[DATA]], i16 [[PORT]])

void test_outdword(unsigned short port, unsigned long data) {
    return __outdword(port, data);
}
// CHECK-LABEL: void @test_outdword(
// CHECK-SAME:  [[PORT:%.*]],
// CHECK-SAME:  [[DATA:%.*]])
// CHECK:       tail call void asm sideeffect "outl ${0:k}, ${1:w}", "{ax},N{dx},~{memory},~{dirflag},~{fpsr},~{flags}"(i32 [[DATA]], i16 [[PORT]])

#if defined(__x86_64__)

char test__readgsbyte(unsigned long Offset) {
  return __readgsbyte(++Offset);
}
// CHECK-X64-LABEL: define dso_local i8 @test__readgsbyte(i32 noundef %Offset)
// CHECK-X64:   %inc = add i32 %Offset, 1
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %inc to i64
// CHECK-X64:   [[PTR:%[0-9]+]] = inttoptr i64 [[ZEXT]] to ptr addrspace(256)
// CHECK-X64:   [[VALUE:%[0-9]+]] = load volatile i8, ptr addrspace(256) [[PTR]], align 1
// CHECK-X64:   ret i8 [[VALUE:%[0-9]+]]

short test__readgsword(unsigned long Offset) {
  return __readgsword(++Offset);
}
// CHECK-X64-LABEL: define dso_local i16 @test__readgsword(i32 noundef %Offset)
// CHECK-X64:   %inc = add i32 %Offset, 1
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %inc to i64
// CHECK-X64:   [[PTR:%[0-9]+]] = inttoptr i64 [[ZEXT]] to ptr addrspace(256)
// CHECK-X64:   [[VALUE:%[0-9]+]] = load volatile i16, ptr addrspace(256) [[PTR]], align 2
// CHECK-X64:   ret i16 [[VALUE:%[0-9]+]]

long test__readgsdword(unsigned long Offset) {
  return __readgsdword(++Offset);
}
// CHECK-X64-LABEL: define dso_local i32 @test__readgsdword(i32 noundef %Offset)
// CHECK-X64:   %inc = add i32 %Offset, 1
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %inc to i64
// CHECK-X64:   [[PTR:%[0-9]+]] = inttoptr i64 [[ZEXT]] to ptr addrspace(256)
// CHECK-X64:   [[VALUE:%[0-9]+]] = load volatile i32, ptr addrspace(256) [[PTR]], align 4
// CHECK-X64:   ret i32 [[VALUE:%[0-9]+]]

long long test__readgsqword(unsigned long Offset) {
  return __readgsqword(++Offset);
}
// CHECK-X64-LABEL: define dso_local i64 @test__readgsqword(i32 noundef %Offset)
// CHECK-X64:   %inc = add i32 %Offset, 1
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %inc to i64
// CHECK-X64:   [[PTR:%[0-9]+]] = inttoptr i64 [[ZEXT]] to ptr addrspace(256)
// CHECK-X64:   [[VALUE:%[0-9]+]] = load volatile i64, ptr addrspace(256) [[PTR]], align 8
// CHECK-X64:   ret i64 [[VALUE:%[0-9]+]]

void test__writegsbyte(unsigned long Offset, unsigned char Data) {
  __writegsbyte(Offset, Data);
}
// CHECK-X64-LABEL: define dso_local void @test__writegsbyte(i32 noundef %Offset, i8 noundef %Data)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   [[PTR:%[0-9]+]] = inttoptr i64 [[ZEXT]] to ptr addrspace(256)
// CHECK-X64:   store volatile i8 %Data, ptr addrspace(256) [[PTR]], align 1

void test__writegsword(unsigned long Offset, unsigned short Data) {
  __writegsword(Offset, Data);
}
// CHECK-X64-LABEL: define dso_local void @test__writegsword(i32 noundef %Offset, i16 noundef %Data)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   [[PTR:%[0-9]+]] = inttoptr i64 [[ZEXT]] to ptr addrspace(256)
// CHECK-X64:   store volatile i16 %Data, ptr addrspace(256) [[PTR]], align 2

void test__writegsdword(unsigned long Offset, unsigned long Data) {
  __writegsdword(Offset, Data);
}
// CHECK-X64-LABEL: define dso_local void @test__writegsdword(i32 noundef %Offset, i32 noundef %Data)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   [[PTR:%[0-9]+]] = inttoptr i64 [[ZEXT]] to ptr addrspace(256)
// CHECK-X64:   store volatile i32 %Data, ptr addrspace(256) [[PTR]], align 4

void test__writegsqword(unsigned long Offset, unsigned long long Data) {
  __writegsqword(Offset, Data);
}
// CHECK-X64-LABEL: define dso_local void @test__writegsqword(i32 noundef %Offset, i64 noundef %Data)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   [[PTR:%[0-9]+]] = inttoptr i64 [[ZEXT]] to ptr addrspace(256)
// CHECK-X64:   store volatile i64 %Data, ptr addrspace(256) [[PTR]], align 8

void test__incgsbyte(unsigned long Offset) {
  __incgsbyte(Offset);
}
// CHECK-X64-LABEL: define dso_local void @test__incgsbyte(i32 noundef %Offset)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   tail call void asm sideeffect "incb %gs:($0)", "r,~{memory},~{dirflag},~{fpsr},~{flags}"(i64 [[ZEXT]])

void test__incgsword(unsigned long Offset) {
  __incgsword(Offset);
}
// CHECK-X64-LABEL: define dso_local void @test__incgsword(i32 noundef %Offset)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   tail call void asm sideeffect "incw %gs:($0)", "r,~{memory},~{dirflag},~{fpsr},~{flags}"(i64 [[ZEXT]])

void test__incgsdword(unsigned long Offset) {
  __incgsdword(Offset);
}
// CHECK-X64-LABEL: define dso_local void @test__incgsdword(i32 noundef %Offset)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   tail call void asm sideeffect "incl %gs:($0)", "r,~{memory},~{dirflag},~{fpsr},~{flags}"(i64 [[ZEXT]])

void test__incgsqword(unsigned long Offset) {
  __incgsqword(Offset);
}
// CHECK-X64-LABEL: define dso_local void @test__incgsqword(i32 noundef %Offset)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   tail call void asm sideeffect "incq %gs:($0)", "r,~{memory},~{dirflag},~{fpsr},~{flags}"(i64 [[ZEXT]])

void test__addgsbyte(unsigned long Offset, unsigned char Data) {
  __addgsbyte(Offset, Data);
}
// CHECK-X64-LABEL: define dso_local void @test__addgsbyte(i32 noundef %Offset, i8 noundef %Data)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   tail call void asm sideeffect "addb ${1:b}, %gs:($0)", "r,q,~{memory},~{dirflag},~{fpsr},~{flags}"(i64 [[ZEXT]], i8 %Data)

void test__addgsword(unsigned long Offset, unsigned short Data) {
  __addgsword(Offset, Data);
}
// CHECK-X64-LABEL: define dso_local void @test__addgsword(i32 noundef %Offset, i16 noundef %Data)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   tail call void asm sideeffect "addw ${1:w}, %gs:($0)", "r,r,~{memory},~{dirflag},~{fpsr},~{flags}"(i64 [[ZEXT]], i16 %Data)

void test__addgsdword(unsigned long Offset, unsigned long Data) {
  __addgsdword(Offset, Data);
}
// CHECK-X64-LABEL: define dso_local void @test__addgsdword(i32 noundef %Offset, i32 noundef %Data)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   tail call void asm sideeffect "addl ${1:k}, %gs:($0)", "r,r,~{memory},~{dirflag},~{fpsr},~{flags}"(i64 [[ZEXT]], i32 %Data)

void test__addgsqword(unsigned long Offset, unsigned long long Data) {
  __addgsqword(Offset, Data);
}
// CHECK-X64-LABEL: define dso_local void @test__addgsqword(i32 noundef %Offset, i64 noundef %Data)
// CHECK-X64:   [[ZEXT:%[0-9]+]] = zext i32 %Offset to i64
// CHECK-X64:   tail call void asm sideeffect "addq ${1:q}, %gs:($0)", "r,r,~{memory},~{dirflag},~{fpsr},~{flags}"(i64 [[ZEXT]], i64 %Data)

__int64 test__mulh(__int64 a, __int64 b) {
  return __mulh(a, b);
}
// CHECK-X64-LABEL: define dso_local range(i64 -4611686018427387904, 4611686018427387905) i64 @test__mulh(i64 noundef %a, i64 noundef %b)
// CHECK-X64: = tail call i64 @llvm.smulh.i64(i64 %a, i64 %b)

unsigned __int64 test__umulh(unsigned __int64 a, unsigned __int64 b) {
  return __umulh(a, b);
}
// CHECK-X64-LABEL: define dso_local range(i64 0, -1) i64 @test__umulh(i64 noundef %a, i64 noundef %b)
// CHECK-X64: = tail call i64 @llvm.umulh.i64(i64 %a, i64 %b)

__int64 test_mul128(__int64 Multiplier,
                    __int64 Multiplicand,
                    __int64 *HighProduct) {
  return _mul128(Multiplier, Multiplicand, HighProduct);
}
// CHECK-X64-LABEL: define dso_local i64 @test_mul128(i64 noundef %Multiplier, i64 noundef %Multiplicand, ptr{{.*}} initializes((0, 8)) %HighProduct)
// CHECK-X64: = sext i64 %Multiplier to i128
// CHECK-X64: = sext i64 %Multiplicand to i128
// CHECK-X64: = mul nsw i128 %
// CHECK-X64: store i64 %
// CHECK-X64: ret i64 %

unsigned __int64 test_umul128(unsigned __int64 Multiplier,
                              unsigned __int64 Multiplicand,
                              unsigned __int64 *HighProduct) {
  return _umul128(Multiplier, Multiplicand, HighProduct);
}
// CHECK-X64-LABEL: define dso_local i64 @test_umul128(i64 noundef %Multiplier, i64 noundef %Multiplicand, ptr{{.*}} initializes((0, 8)) %HighProduct)
// CHECK-X64: = zext i64 %Multiplier to i128
// CHECK-X64: = zext i64 %Multiplicand to i128
// CHECK-X64: = mul nuw i128 %
// CHECK-X64: store i64 %
// CHECK-X64: ret i64 %

unsigned __int64 test__shiftleft128(unsigned __int64 l, unsigned __int64 h,
                                    unsigned char d) {
  return __shiftleft128(l, h, d);
}
// CHECK-X64-LABEL: define dso_local noundef i64 @test__shiftleft128(i64 noundef %l, i64 noundef %h, i8 noundef %d)
// CHECK-X64: = zext i8 %{{.*}} to i64
// CHECK-X64: = tail call i64 @llvm.fshl.i64(i64 %h, i64 %l, i64 %{{.*}})
// CHECK-X64:  ret i64 %

unsigned __int64 test__shiftright128(unsigned __int64 l, unsigned __int64 h,
                                     unsigned char d) {
  return __shiftright128(l, h, d);
}
// CHECK-X64-LABEL: define dso_local noundef i64 @test__shiftright128(i64 noundef %l, i64 noundef %h, i8 noundef %d)
// CHECK-X64: = zext i8 %{{.*}} to i64
// CHECK-X64: = tail call i64 @llvm.fshr.i64(i64 %h, i64 %l, i64 %{{.*}})
// CHECK-X64:  ret i64 %

#endif // defined(__x86_64__)
