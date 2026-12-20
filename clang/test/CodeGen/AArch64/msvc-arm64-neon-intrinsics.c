// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=BASE
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility -target-feature +aes -target-feature +sha2 -target-feature +sha3 -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=CRYPTO

typedef union __declspec(intrin_type) __n8 { unsigned __int8 n8_u8[1]; } __n8;
typedef union __declspec(intrin_type) __declspec(align(2)) __n16 { unsigned __int16 n16_u16[1]; } __n16;
typedef union __declspec(intrin_type) __declspec(align(8)) __n64 { unsigned __int64 n64_u64[1]; } __n64;
typedef union __declspec(intrin_type) __declspec(align(16)) __n128 { unsigned __int64 n128_u64[2]; } __n128;

__n128 neon_ld1m_q64(const __int64 *);
void neon_st1m_q64(__int64 *, __n128);
__n128 neon_eorq(__n128, __n128);
__n128 neon_addq32(__n128, __n128);
__n128 neon_ushriq32(__n128, const __int32);
__n128 neon_sshriq32(__n128, const __int32);
__n128 neon_extq32(__n128, __n128, const __int32);
__n128 neon_cmeq32_unused(void);
__n64 neon_cmeq32(__n64, __n64);
__n8 neon_addv8(__n64);
float neon_addvq32(__n128);
__n64 neon_tbl1_8(__n64, __n64);
__n128 neon_aese(__n128, __n128);
__n128 neon_sha256h(__n128, __n128, __n128);
__n128 neon_sha512h(__n128, __n128, __n128);
__n128 neon_pmull2_64(__n128, __n128);

// BASE-NOT: declare {{.*}} @neon_
// CRYPTO-NOT: declare {{.*}} @neon_

// BASE-LABEL: define dso_local void @test_btrfs_xor(ptr {{.*}} %dst, ptr {{.*}} %src)
// BASE: load <2 x i64>, ptr %dst, align 8
// BASE: load <2 x i64>, ptr %src, align 8
// BASE: xor <2 x i64>
// BASE: store <2 x i64> {{.*}}, ptr %dst, align 8
void test_btrfs_xor(__int64 *dst, const __int64 *src) {
  __n128 a = neon_ld1m_q64(dst);
  __n128 b = neon_ld1m_q64(src);
  neon_st1m_q64(dst, neon_eorq(a, b));
}

// Shift-by-width edge case: ushr by 32 -> zero, sshr by 32 -> ashr by 31 (no poison).
// BASE-LABEL: define dso_local <2 x i64> @test_shift_width(<2 x i64> {{.*}})
// BASE: ashr <4 x i32> {{.*}}, splat (i32 31)
__n128 test_shift_width(__n128 a) {
  __n128 z = neon_ushriq32(a, 32);
  __n128 s = neon_sshriq32(a, 32);
  return neon_addq32(z, s);
}

// BASE-LABEL: define dso_local <2 x i64> @test_ext_cmp_tbl(<2 x i64> {{.*}}, <2 x i64> {{.*}}, <1 x i64> {{.*}}, <1 x i64> {{.*}})
// BASE: shufflevector <4 x i32>
__n128 test_ext_cmp_tbl(__n128 a, __n128 b, __n64 c, __n64 d) {
  __n64 cm = neon_cmeq32(c, d);
  __n64 tb = neon_tbl1_8(cm, d);
  (void)neon_addv8(tb);
  (void)neon_addvq32(a);
  return neon_extq32(a, b, 1);
}

// Without +aes/+sha2/+sha3, crypto intrinsics lower via feature-isolated thunks;
// with +aes/+sha2/+sha3, they lower inline.
// BASE-LABEL: define dso_local <2 x i64> @test_crypto(
// BASE: call <16 x i8> @__clang_msvc_arm64_neon_thunk_neon_aese_
// BASE: call <4 x i32> @__clang_msvc_arm64_neon_thunk_neon_sha256h_
// BASE: call <2 x i64> @__clang_msvc_arm64_neon_thunk_neon_sha512h_
// BASE: call <16 x i8> @__clang_msvc_arm64_neon_thunk_neon_pmull2_64_
// CRYPTO-LABEL: define dso_local <2 x i64> @test_crypto(
// CRYPTO: call <16 x i8> @llvm.aarch64.crypto.aese
// CRYPTO: call <4 x i32> @llvm.aarch64.crypto.sha256h
// CRYPTO: call <2 x i64> @llvm.aarch64.crypto.sha512h
// CRYPTO: call <16 x i8> @llvm.aarch64.neon.pmull64
// CRYPTO-NOT: __clang_msvc_arm64_neon_thunk_
__n128 test_crypto(__n128 a, __n128 b, __n128 c) {
  __n128 r = neon_aese(a, b);
  r = neon_sha256h(r, b, c);
  r = neon_sha512h(r, b, c);
  return neon_pmull2_64(r, b);
}
