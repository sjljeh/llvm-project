// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility -fsyntax-only -verify %s

typedef union __declspec(intrin_type) __declspec(align(8)) __n64 { unsigned __int64 u[1]; } __n64;
typedef union __declspec(intrin_type) __declspec(align(16)) __n128 { unsigned __int64 u[2]; } __n128;

__n64 neon_shli8(__n64, const __int32);
__n64 neon_ushri8(__n64, const __int32);
__n128 neon_extq32(__n128, __n128, const __int32);
__n64 neon_insr16(__n64, const __int32, __int32);

void test(__n64 a, __n128 q, int rt) {
  (void)neon_shli8(a, 0);
  (void)neon_shli8(a, 7);
  (void)neon_shli8(a, 8); // expected-error {{argument value 8 is outside the valid range [0, 7]}}
  (void)neon_ushri8(a, 1);
  (void)neon_ushri8(a, 8);
  (void)neon_ushri8(a, 0); // expected-error {{argument value 0 is outside the valid range [1, 8]}}
  (void)neon_extq32(q, q, 4); // expected-error {{argument value 4 is outside the valid range [0, 3]}}
  (void)neon_insr16(a, rt, 0); // expected-error {{argument to 'neon_insr16' must be a constant integer}}
  __builtin_msvc_arm64_neon(); // expected-error {{builtin is not supported on this target}}
}
