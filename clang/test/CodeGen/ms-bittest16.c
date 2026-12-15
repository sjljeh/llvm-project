// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.53 \
// RUN:   -triple x86_64-pc-windows-msvc -emit-llvm %s -o - | FileCheck %s --check-prefix=X64
// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.53 \
// RUN:   -triple aarch64-pc-windows-msvc -emit-llvm %s -o - | FileCheck %s --check-prefix=ARM64

typedef __SIZE_TYPE__ size_t;
#include <intrin.h>

// X64-LABEL: define dso_local {{.*}}i8 @test_bittest16
// X64: call i8 asm sideeffect "btw $2, ($1)", "={@ccc},r,r,~{cc},~{memory}
// ARM64-LABEL: define dso_local {{.*}}i8 @test_bittest16
// ARM64: ashr i16 %{{.*}}, 3
// ARM64: load i8, ptr
unsigned char test_bittest16(short const *base, short bit) {
  return _bittest16(base, bit);
}

// X64-LABEL: define dso_local {{.*}}i8 @test_bittestandcomplement16
// X64: call i8 asm sideeffect "btcw $2, ($1)", "={@ccc},r,r,~{cc},~{memory}
// ARM64-LABEL: define dso_local {{.*}}i8 @test_bittestandcomplement16
// ARM64: xor i8
unsigned char test_bittestandcomplement16(short *base, short bit) {
  return _bittestandcomplement16(base, bit);
}

// X64-LABEL: define dso_local {{.*}}i8 @test_bittestandreset16
// X64: call i8 asm sideeffect "btrw $2, ($1)", "={@ccc},r,r,~{cc},~{memory}
// ARM64-LABEL: define dso_local {{.*}}i8 @test_bittestandreset16
// ARM64: and i8
unsigned char test_bittestandreset16(short *base, short bit) {
  return _bittestandreset16(base, bit);
}

// X64-LABEL: define dso_local {{.*}}i8 @test_bittestandset16
// X64: call i8 asm sideeffect "btsw $2, ($1)", "={@ccc},r,r,~{cc},~{memory}
// ARM64-LABEL: define dso_local {{.*}}i8 @test_bittestandset16
// ARM64: or i8
unsigned char test_bittestandset16(short *base, short bit) {
  return _bittestandset16(base, bit);
}

// X64-LABEL: define dso_local {{.*}}i8 @test_interlockedbittestandset16
// X64: call i8 asm sideeffect "lock btsw $2, ($1)", "={@ccc},r,r,~{cc},~{memory}
// ARM64-LABEL: define dso_local {{.*}}i8 @test_interlockedbittestandset16
// ARM64: atomicrmw or ptr %{{.*}}, i8 %{{.*}} seq_cst
unsigned char test_interlockedbittestandset16(short volatile *base, short bit) {
  return _interlockedbittestandset16(base, bit);
}

// X64-LABEL: define dso_local {{.*}}i8 @test_interlockedbittestandreset16
// X64: call i8 asm sideeffect "lock btrw $2, ($1)", "={@ccc},r,r,~{cc},~{memory}
// ARM64-LABEL: define dso_local {{.*}}i8 @test_interlockedbittestandreset16
// ARM64: atomicrmw and ptr %{{.*}}, i8 %{{.*}} seq_cst
unsigned char test_interlockedbittestandreset16(short volatile *base, short bit) {
  return _interlockedbittestandreset16(base, bit);
}

#if defined(__aarch64__)
// ARM64-LABEL: define dso_local {{.*}}i8 @test_arm64_orderings
// ARM64: atomicrmw or ptr %{{.*}}, i8 %{{.*}} acquire
// ARM64: atomicrmw or ptr %{{.*}}, i8 %{{.*}} monotonic
// ARM64: atomicrmw or ptr %{{.*}}, i8 %{{.*}} release
// ARM64: atomicrmw and ptr %{{.*}}, i8 %{{.*}} acquire
// ARM64: atomicrmw and ptr %{{.*}}, i8 %{{.*}} monotonic
// ARM64: atomicrmw and ptr %{{.*}}, i8 %{{.*}} release
unsigned char test_arm64_orderings(short volatile *base, short bit) {
  unsigned char r = 0;
  r |= _interlockedbittestandset16_acq(base, bit);
  r |= _interlockedbittestandset16_nf(base, bit);
  r |= _interlockedbittestandset16_rel(base, bit);
  r |= _interlockedbittestandreset16_acq(base, bit);
  r |= _interlockedbittestandreset16_nf(base, bit);
  r |= _interlockedbittestandreset16_rel(base, bit);
  return r;
}
#endif

#if defined(__x86_64__)
#include <immintrin.h>
// X64-LABEL: define dso_local {{.*}}i8 @test_x64_hle
// X64: call i8 asm sideeffect ".byte 0xf2 ; lock ; $(btsw $2, ($1)$|bts word ptr [$1], $2$)"
// X64: call i8 asm sideeffect ".byte 0xf3 ; lock ; $(btsw $2, ($1)$|bts word ptr [$1], $2$)"
// X64: call i8 asm sideeffect ".byte 0xf2 ; lock ; $(btrw $2, ($1)$|btr word ptr [$1], $2$)"
// X64: call i8 asm sideeffect ".byte 0xf3 ; lock ; $(btrw $2, ($1)$|btr word ptr [$1], $2$)"
unsigned char test_x64_hle(short *base, short bit) {
  unsigned char r = 0;
  r |= _interlockedbittestandset16_HLEAcquire(base, bit);
  r |= _interlockedbittestandset16_HLERelease(base, bit);
  r |= _interlockedbittestandreset16_HLEAcquire(base, bit);
  r |= _interlockedbittestandreset16_HLERelease(base, bit);
  return r;
}
#endif
