// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility -funwind-tables=2 -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=BASE
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility -funwind-tables=2 -target-feature +aes -target-feature +sha2 -target-feature +sha3 -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=CRYPTO

typedef union __declspec(intrin_type) __n8 { unsigned __int8 n8_u8[1]; } __n8;
typedef union __declspec(intrin_type) __declspec(align(2)) __n16 { unsigned __int16 n16_u16[1]; } __n16;
typedef union __declspec(intrin_type) __declspec(align(8)) __n64 { unsigned __int64 n64_u64[1]; } __n64;
typedef union __declspec(intrin_type) __declspec(align(16)) __n128 { unsigned __int64 n128_u64[2]; } __n128;

__n64 neon_ld1m_64(const __int64 *);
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
__n64 neon_fadd16(__n64, __n64);
__n128 neon_faddq16(__n128, __n128);
__n64 neon_fcmeq16(__n64, __n64);
__n128 neon_fcmeqq16(__n128, __n128);
__int8 neon_smov8(__n64, const __int32);
__int64 neon_smov64_8(__n64, const __int32);
__int64 neon_smov64_16(__n64, const __int32);
__int64 neon_smov64_32(__n64, const __int32);
__n128 neon_aese(__n128, __n128);
__n128 neon_sha256h(__n128, __n128, __n128);
__n128 neon_sha512h(__n128, __n128, __n128);
__n128 neon_pmull2_64(__n128, __n128);

// Invalid or non-MSVC-intrinsic signatures must stay external calls (never hijack or emit bad IR).
__n64 neon_trn1_64(__n64, __n64);
__n64 neon_addvq64(__n128);
__n64 neon_fadd8(__n64, __n64);
__n64 neon_dupr64(int);

// BASE-LABEL: define dso_local void @test_btrfs_xor(ptr {{.*}} %dst, ptr {{.*}} %src)
// BASE: load <2 x i64>, ptr %dst, align 1
// BASE: load <2 x i64>, ptr %src, align 1
// BASE: xor <2 x i64>
// BASE: store <2 x i64> {{.*}}, ptr %dst, align 1
void test_btrfs_xor(__int64 *dst, const __int64 *src) {
  __n128 a = neon_ld1m_q64(dst);
  __n128 b = neon_ld1m_q64(src);
  neon_st1m_q64(dst, neon_eorq(a, b));
}

// Even with MSVC <arm64_neon.h>'s explicit (const __int64 *) cast, ld1 must use align 1.
// BASE-LABEL: define dso_local <1 x i64> @test_unaligned_ld1(ptr {{.*}} %p)
// BASE: load <1 x i64>, ptr %p, align 1
__n64 test_unaligned_ld1(const __unaligned __int64 *p) {
  return neon_ld1m_64((const __int64 *)p);
}

// 16-bit FP NEON must use <4 x half> / <8 x half>, never double.
// BASE-LABEL: define dso_local <1 x i64> @test_fadd16(<1 x i64> {{.*}}, <1 x i64> {{.*}})
// BASE: fadd <4 x half>
// BASE-NOT: double
__n64 test_fadd16(__n64 a, __n64 b) { return neon_fadd16(a, b); }

// BASE-LABEL: define dso_local <2 x i64> @test_faddq16(<2 x i64> {{.*}}, <2 x i64> {{.*}})
// BASE: fadd <8 x half>
__n128 test_faddq16(__n128 a, __n128 b) { return neon_faddq16(a, b); }

// BASE-LABEL: define dso_local <1 x i64> @test_fcmeq16(<1 x i64> {{.*}}, <1 x i64> {{.*}})
// BASE: fcmp oeq <4 x half>
__n64 test_fcmeq16(__n64 a, __n64 b) { return neon_fcmeq16(a, b); }

// BASE-LABEL: define dso_local <2 x i64> @test_fcmeqq16(<2 x i64> {{.*}}, <2 x i64> {{.*}})
// BASE: fcmp oeq <8 x half>
__n128 test_fcmeqq16(__n128 a, __n128 b) { return neon_fcmeqq16(a, b); }

// neon_smov64_* must lower with sign-extension to i64.
// BASE-LABEL: define dso_local {{.*}}i64 @test_smov64(<1 x i64> {{.*}})
// BASE: sext i8 {{.*}} to i64
// BASE: sext i16 {{.*}} to i64
// BASE: sext i32 {{.*}} to i64
__int64 test_smov64(__n64 v) {
  return neon_smov64_8(v, 1) + neon_smov64_16(v, 2) + neon_smov64_32(v, 1) + neon_smov8(v, 0);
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

// Non-intrinsic / mismatched declarations remain plain external calls.
// BASE-LABEL: define dso_local <1 x i64> @test_external_fallback(
// BASE: call <1 x i64> @neon_trn1_64(
// BASE: call <1 x i64> @neon_addvq64(
// BASE: call <1 x i64> @neon_fadd8(
// BASE: call <1 x i64> @neon_dupr64(
__n64 test_external_fallback(__n64 a, __n64 b, __n128 q, int x) {
  __n64 r = neon_trn1_64(a, b);
  (void)neon_addvq64(q);
  (void)neon_fadd8(r, b);
  return neon_dupr64(x);
}

// Without +aes/+sha2/+sha3, crypto intrinsics lower via feature-isolated thunks
// inheriting caller section and uwtable; with +aes/+sha2/+sha3, they lower inline.
// BASE-LABEL: define dso_local <2 x i64> @test_crypto(
// BASE: section "NONPAGE"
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
#pragma code_seg("NONPAGE")
__n128 test_crypto(__n128 a, __n128 b, __n128 c) {
  __n128 r = neon_aese(a, b);
  r = neon_sha256h(r, b, c);
  r = neon_sha512h(r, b, c);
  return neon_pmull2_64(r, b);
}
#pragma code_seg()

// BASE-DAG: define linkonce_odr dso_local <2 x i64> @__clang_msvc_arm64_neon_thunk_neon_sha512h_{{.*}} #[[SHA3_ATTR:[0-9]+]] section "NONPAGE" comdat
// BASE-DAG: attributes #[[SHA3_ATTR]] = { {{.*}}noinline{{.*}}uwtable{{.*}}"target-features"="{{[^"]*}}+sha3,+sha2{{[^"]*}}"{{.*}} }
