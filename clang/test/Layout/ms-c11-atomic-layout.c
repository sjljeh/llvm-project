// RUN: %clang_cc1 -std=c11 -triple x86_64-pc-windows-msvc -fsyntax-only -verify %s
// RUN: %clang_cc1 -std=c11 -triple x86_64-pc-windows-msvc -fms-compatibility-version=19.35 -fsyntax-only -verify %s
// RUN: %clang_cc1 -std=c11 -triple i686-pc-windows-msvc -fsyntax-only -verify %s
// RUN: %clang_cc1 -std=c11 -triple aarch64-pc-windows-msvc -fsyntax-only -verify %s
// RUN: %clang_cc1 -std=c11 -triple x86_64-pc-windows-msvc -target-feature +cx16 -fclang-abi-compat=23 -DCOMPAT23 -fsyntax-only -verify %s
// RUN: %clang_cc1 -std=c11 -triple x86_64-pc-windows-msvc -fms-compatibility-version=19.29 -target-feature +cx16 -DCOMPAT23 -fsyntax-only -verify %s
// expected-no-diagnostics

// Verify the Windows MSVC C11/C23 _Atomic(T) layout ABI:
// - Sizes 1, 2, 4, and 8 bytes are lock-free (no embedded spinlock).
// - All other sizes embed a 4-byte spinlock at offset 0, followed by payload T
//   at byte offset max(4, alignof(T)), padded to a multiple of max(4, alignof(T)).

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

struct S1_a1 { u8 b[1]; };
struct S2_a1 { u8 b[2]; };
struct S3_a1 { u8 b[3]; };
struct S4_a1 { u8 b[4]; };
struct S5_a1 { u8 b[5]; };
struct S6_a1 { u8 b[6]; };
struct S6_a2 { u16 b[3]; };
struct S7_a1 { u8 b[7]; };
struct S8_a1 { u8 b[8]; };
struct S8_a4 { u32 b[2]; };
struct Align8_S3 { _Alignas(8) u8 b[3]; };
struct S9_a1 { u8 b[9]; };
struct S12_a4 { u32 b[3]; };
struct S16_a1 { u8 b[16]; };
struct S16_a4 { u32 b[4]; };
struct S16_a8 { u64 b[2]; };
struct S24_a8 { u64 b[3]; };
struct S32_a8 { u64 b[4]; };
struct Align16_S16 { _Alignas(16) u8 b[16]; };
struct Align32_S32 { _Alignas(32) u8 b[32]; };
struct Align64_S64 { _Alignas(64) u8 b[64]; };
typedef struct S3_a1 __attribute__((aligned(16))) Aligned16_S3;

// Lock-free types: sizeof in {1, 2, 4, 8}
#ifndef COMPAT23
_Static_assert(sizeof(_Atomic(_Bool)) == 1 && _Alignof(_Atomic(_Bool)) == 1, "");
_Static_assert(sizeof(_Atomic(char)) == 1 && _Alignof(_Atomic(char)) == 1, "");
_Static_assert(sizeof(_Atomic(struct S1_a1)) == 1 && _Alignof(_Atomic(struct S1_a1)) == 1, "");
_Static_assert(sizeof(_Atomic(short)) == 2 && _Alignof(_Atomic(short)) == 2, "");
_Static_assert(sizeof(_Atomic(struct S2_a1)) == 2 && _Alignof(_Atomic(struct S2_a1)) == 2, "");
_Static_assert(sizeof(_Atomic(int)) == 4 && _Alignof(_Atomic(int)) == 4, "");
_Static_assert(sizeof(_Atomic(struct S4_a1)) == 4 && _Alignof(_Atomic(struct S4_a1)) == 4, "");
_Static_assert(sizeof(_Atomic(long long)) == 8 && _Alignof(_Atomic(long long)) == 8, "");
_Static_assert(sizeof(_Atomic(struct S8_a1)) == 8 && _Alignof(_Atomic(struct S8_a1)) == 8, "");
_Static_assert(sizeof(_Atomic(struct S8_a4)) == 8 && _Alignof(_Atomic(struct S8_a4)) == 8, "");
_Static_assert(sizeof(_Atomic(struct Align8_S3)) == 8 && _Alignof(_Atomic(struct Align8_S3)) == 8, "");

// Non-lock-free types: 4-byte spinlock @ 0, payload @ max(4, alignof(T))
_Static_assert(sizeof(_Atomic(struct S3_a1)) == 8 && _Alignof(_Atomic(struct S3_a1)) == 4, "");
_Static_assert(sizeof(_Atomic(struct S5_a1)) == 12 && _Alignof(_Atomic(struct S5_a1)) == 4, "");
_Static_assert(sizeof(_Atomic(struct S6_a1)) == 12 && _Alignof(_Atomic(struct S6_a1)) == 4, "");
_Static_assert(sizeof(_Atomic(struct S6_a2)) == 12 && _Alignof(_Atomic(struct S6_a2)) == 4, "");
_Static_assert(sizeof(_Atomic(struct S7_a1)) == 12 && _Alignof(_Atomic(struct S7_a1)) == 4, "");
_Static_assert(sizeof(_Atomic(struct S9_a1)) == 16 && _Alignof(_Atomic(struct S9_a1)) == 4, "");
_Static_assert(sizeof(_Atomic(struct S12_a4)) == 16 && _Alignof(_Atomic(struct S12_a4)) == 4, "");
_Static_assert(sizeof(_Atomic(struct S16_a1)) == 20 && _Alignof(_Atomic(struct S16_a1)) == 4, "");
_Static_assert(sizeof(_Atomic(struct S16_a4)) == 20 && _Alignof(_Atomic(struct S16_a4)) == 4, "");
_Static_assert(sizeof(_Atomic(struct S16_a8)) == 24 && _Alignof(_Atomic(struct S16_a8)) == 8, "");
_Static_assert(sizeof(_Atomic(struct S24_a8)) == 32 && _Alignof(_Atomic(struct S24_a8)) == 8, "");
_Static_assert(sizeof(_Atomic(struct S32_a8)) == 40 && _Alignof(_Atomic(struct S32_a8)) == 8, "");
_Static_assert(sizeof(_Atomic(struct Align16_S16)) == 32 && _Alignof(_Atomic(struct Align16_S16)) == 16, "");
_Static_assert(sizeof(_Atomic(struct Align32_S32)) == 64 && _Alignof(_Atomic(struct Align32_S32)) == 32, "");
_Static_assert(sizeof(_Atomic(struct Align64_S64)) == 128 && _Alignof(_Atomic(struct Align64_S64)) == 64, "");
_Static_assert(sizeof(_Atomic(Aligned16_S3)) == 32 && _Alignof(_Atomic(Aligned16_S3)) == 16, "");
_Static_assert(sizeof(_Atomic(_Complex double)) == 24 && _Alignof(_Atomic(_Complex double)) == 8, "");

// Enclosing struct layout check
struct Holder {
  char tag;
  _Atomic(struct S3_a1) a3;
  _Atomic(struct S16_a8) a16;
  _Atomic(struct Align32_S32) a32;
};
_Static_assert(__builtin_offsetof(struct Holder, a3) == 4, "");
_Static_assert(__builtin_offsetof(struct Holder, a16) == 16, "");
_Static_assert(__builtin_offsetof(struct Holder, a32) == 64, "");
_Static_assert(sizeof(struct Holder) == 128, "");

// #pragma pack(1): lock-free _Atomic(T) whose alignment was raised to sizeof(T)
// (S2/S4/S8) and over-aligned _Atomic(Align8/Align16) resist #pragma pack(1),
// while naturally aligned scalar _Atomic(short/int/long long) pack to 1.
#pragma pack(push, 1)
struct PackShort { char c; _Atomic(short) m; char d; };
struct PackInt { char c; _Atomic(int) m; char d; };
struct PackLL { char c; _Atomic(long long) m; char d; };
struct PackS2 { char c; _Atomic(struct S2_a1) m; char d; };
struct PackS4 { char c; _Atomic(struct S4_a1) m; char d; };
struct PackS8 { char c; _Atomic(struct S8_a1) m; char d; };
struct PackAL8 { char c; _Atomic(struct Align8_S3) m; char d; };
struct PackAL16 { char c; _Atomic(struct Align16_S16) m; char d; };
#pragma pack(pop)
_Static_assert(__builtin_offsetof(struct PackShort, m) == 1 && sizeof(struct PackShort) == 4, "");
_Static_assert(__builtin_offsetof(struct PackInt, m) == 1 && sizeof(struct PackInt) == 6, "");
_Static_assert(__builtin_offsetof(struct PackLL, m) == 1 && sizeof(struct PackLL) == 10, "");
_Static_assert(__builtin_offsetof(struct PackS2, m) == 2 && sizeof(struct PackS2) == 6, "");
_Static_assert(__builtin_offsetof(struct PackS4, m) == 4 && sizeof(struct PackS4) == 12, "");
_Static_assert(__builtin_offsetof(struct PackS8, m) == 8 && sizeof(struct PackS8) == 24, "");
_Static_assert(__builtin_offsetof(struct PackAL8, m) == 8 && sizeof(struct PackAL8) == 24, "");
_Static_assert(__builtin_offsetof(struct PackAL16, m) == 16 && sizeof(struct PackAL16) == 64, "");

// Constant folding of __c11_atomic_is_lock_free on Windows MSVC
_Static_assert(__c11_atomic_is_lock_free(0) == 0, "");
_Static_assert(__c11_atomic_is_lock_free(1) == 1, "");
_Static_assert(__c11_atomic_is_lock_free(2) == 1, "");
_Static_assert(__c11_atomic_is_lock_free(3) == 0, "");
_Static_assert(__c11_atomic_is_lock_free(4) == 1, "");
_Static_assert(__c11_atomic_is_lock_free(5) == 0, "");
_Static_assert(__c11_atomic_is_lock_free(8) == 1, "");
_Static_assert(__c11_atomic_is_lock_free(12) == 0, "");
_Static_assert(__c11_atomic_is_lock_free(16) == 0, "");
_Static_assert(__c11_atomic_is_lock_free(32) == 0, "");

// Verify __typeof_unqual__ extracts payload size for atomic_is_lock_free
_Atomic(struct S3_a1) g_s3;
_Atomic(struct S16_a8) g_s16;
_Atomic(int) g_i;
_Static_assert(sizeof(__typeof_unqual__(g_s3)) == 3, "");
_Static_assert(__c11_atomic_is_lock_free(sizeof(__typeof_unqual__(g_s3))) == 0, "");
_Static_assert(__c11_atomic_is_lock_free(sizeof(__typeof_unqual__(g_s16))) == 0, "");
_Static_assert(__c11_atomic_is_lock_free(sizeof(__typeof_unqual__(g_i))) == 1, "");
#else
// Under -fclang-abi-compat=23, preserve legacy Clang _Atomic(T) layout without
// the embedded 4-byte spinlock (16-byte types stay 16 bytes and lock-free with +cx16).
_Static_assert(sizeof(_Atomic(struct S3_a1)) == 4 && _Alignof(_Atomic(struct S3_a1)) == 4, "");
_Static_assert(sizeof(_Atomic(struct S16_a8)) == 16 && _Alignof(_Atomic(struct S16_a8)) == 16, "");
_Static_assert(sizeof(_Atomic(struct S24_a8)) == 24 && _Alignof(_Atomic(struct S24_a8)) == 8, "");
_Static_assert(__c11_atomic_is_lock_free(16) == 1, "");
#endif
