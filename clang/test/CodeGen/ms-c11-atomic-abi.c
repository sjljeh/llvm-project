// RUN: %clang_cc1 -std=c11 -triple x86_64-pc-windows-msvc -target-feature +cx16 -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,X64
// RUN: %clang_cc1 -std=c11 -triple x86_64-pc-windows-msvc -fms-compatibility-version=19.35 -target-feature +cx16 -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,X64
// RUN: %clang_cc1 -std=c11 -triple i686-pc-windows-msvc -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,X86
// RUN: %clang_cc1 -std=c11 -triple aarch64-pc-windows-msvc -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,ARM64
// RUN: %clang_cc1 -std=c11 -triple x86_64-pc-windows-msvc -target-feature +cx16 -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=COMPAT23
// RUN: %clang_cc1 -std=c11 -triple x86_64-pc-windows-msvc -fms-compatibility-version=19.29 -target-feature +cx16 -emit-llvm -o - %s | FileCheck %s --check-prefix=COMPAT23

// Under -fclang-abi-compat=23, preserve legacy lowering without VCRuntime
// _Atomic_lock_and_* calls or embedded spinlock layouts.
// COMPAT23-NOT: _Atomic_lock_and_
// COMPAT23-NOT: _Atomic_lock_acquire

typedef unsigned char u8;
typedef unsigned long long u64;

struct S3 { u8 b[3]; };
struct S16_a8 { u64 b[2]; };
struct Align16_S16 { _Alignas(16) u8 b[16]; };
struct Align32_S32 { _Alignas(32) u8 b[32]; };

// Global constant initializers: spinlock at offset 0 is 0, payload at max(4, alignof(T)).
// CHECK-DAG: @g_s3 = dso_local global <{ i32, %struct.S3, [1 x i8] }> <{ i32 0, %struct.S3 { [3 x i8] c"\11\12\13" }, [1 x i8] zeroinitializer }>, align {{4|8}}
_Atomic(struct S3) g_s3 = (struct S3){ { 0x11, 0x12, 0x13 } };

// CHECK-DAG: @g_s16 = dso_local global <{ i32, [4 x i8], %struct.S16_a8 }> <{ i32 0, [4 x i8] zeroinitializer, %struct.S16_a8 { [2 x i64] [i64 1, i64 2] } }>, align 8
_Atomic(struct S16_a8) g_s16 = (struct S16_a8){ { 1, 2 } };

// CHECK-DAG: @g_a32 = dso_local global <{ i32, [28 x i8], %struct.Align32_S32 }> zeroinitializer, align 32
_Atomic(struct Align32_S32) g_a32;

// __c11_atomic_init zeroes spinlock and stores payload into field 1 (S3) / field 2 (S16_a8).
// CHECK-LABEL: define dso_local void @init_s3(
// CHECK: call void @llvm.memset.p0.i{{32|64}}(ptr align 4 %{{.*}}, i8 0, i{{32|64}} 8, i1 false)
// CHECK: getelementptr inbounds nuw i8, ptr %{{.*}}, i{{32|64}} 4
void init_s3(_Atomic(struct S3) *p, struct S3 v) {
  __c11_atomic_init(p, v);
}

// CHECK-LABEL: define dso_local void @init_s16(
// CHECK: call void @llvm.memset.p0.i{{32|64}}(ptr align 8 %{{.*}}, i8 0, i{{32|64}} 24, i1 false)
// CHECK: getelementptr inbounds nuw i8, ptr %{{.*}}, i{{32|64}} 8
void init_s16(_Atomic(struct S16_a8) *p, struct S16_a8 v) {
  __c11_atomic_init(p, v);
}

// __c11_atomic_load -> _Atomic_lock_and_load(Obj, Dest, PayloadOffset, ValueSize)
// CHECK-LABEL: define dso_local {{.*}}@load_s3(
// CHECK: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 4, i{{32|64}} noundef 3)
struct S3 load_s3(_Atomic(struct S3) *p) {
  return __c11_atomic_load(p, __ATOMIC_SEQ_CST);
}

// 16-byte _Atomic(S16_a8) must STILL use VCRuntime spinlock even with +cx16 / ARM64!
// CHECK-LABEL: define dso_local {{.*}}@load_s16(
// CHECK: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 8, i{{32|64}} noundef 16)
struct S16_a8 load_s16(_Atomic(struct S16_a8) *p) {
  return __c11_atomic_load(p, __ATOMIC_ACQUIRE);
}

// Over-aligned 32-byte payload sits at offset 32.
// CHECK-LABEL: define dso_local void @load_a32(
// CHECK: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 32, i{{32|64}} noundef 32)
struct Align32_S32 load_a32(_Atomic(struct Align32_S32) *p) {
  return __c11_atomic_load(p, __ATOMIC_SEQ_CST);
}

// __c11_atomic_store -> _Atomic_lock_and_store(Obj, Desired, PayloadOffset, ValueSize)
// CHECK-LABEL: define dso_local void @store_s3(
// CHECK: call void @_Atomic_lock_and_store(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 4, i{{32|64}} noundef 3)
void store_s3(_Atomic(struct S3) *p, struct S3 v) {
  __c11_atomic_store(p, v, __ATOMIC_RELEASE);
}

// CHECK-LABEL: define dso_local void @store_s16(
// CHECK: call void @_Atomic_lock_and_store(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 8, i{{32|64}} noundef 16)
void store_s16(_Atomic(struct S16_a8) *p, struct S16_a8 v) {
  __c11_atomic_store(p, v, __ATOMIC_SEQ_CST);
}

// __c11_atomic_exchange -> _Atomic_lock_and_exchange(Obj, Desired, Dest, PayloadOffset, ValueSize)
// CHECK-LABEL: define dso_local {{.*}}@xchg_s3(
// CHECK: call void @_Atomic_lock_and_exchange(ptr noundef %{{.*}}, ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 4, i{{32|64}} noundef 3)
struct S3 xchg_s3(_Atomic(struct S3) *p, struct S3 v) {
  return __c11_atomic_exchange(p, v, __ATOMIC_ACQ_REL);
}

// Both strong and weak CAS call _Atomic_lock_and_compare_exchange_strong.
// CHECK-LABEL: define dso_local {{.*}}i1 @cas_strong_s3(
// CHECK: call {{.*}}i1 @_Atomic_lock_and_compare_exchange_strong(ptr noundef %{{.*}}, ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 4, i{{32|64}} noundef 3)
_Bool cas_strong_s3(_Atomic(struct S3) *p, struct S3 *exp, struct S3 des) {
  return __c11_atomic_compare_exchange_strong(p, exp, des, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

// CHECK-LABEL: define dso_local {{.*}}i1 @cas_weak_s16(
// CHECK: call {{.*}}i1 @_Atomic_lock_and_compare_exchange_strong(ptr noundef %{{.*}}, ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 8, i{{32|64}} noundef 16)
_Bool cas_weak_s16(_Atomic(struct S16_a8) *p, struct S16_a8 *exp, struct S16_a8 des) {
  return __c11_atomic_compare_exchange_weak(p, exp, des, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

// Direct C11 load/store without explicit builtins.
// _Atomic_lock_and_load must write into the payload field of the atomic temp,
// not offset 0 (the spinlock slot).
// CHECK-LABEL: define dso_local {{.*}}@direct_load_s3(
// CHECK: %[[TEMP:.*]] = alloca <{ i32, %struct.S3, [1 x i8] }>, align 4
// CHECK: %[[PAY:.*]] = getelementptr inbounds nuw i8, ptr %[[TEMP]], i{{32|64}} 4
// CHECK: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %[[PAY]], i32 noundef 4, i{{32|64}} noundef 3)
struct S3 direct_load_s3(_Atomic(struct S3) *p) {
  return *p;
}

// CHECK-LABEL: define dso_local {{.*}}@direct_load_s16(
// CHECK: %[[TEMP16:.*]] = alloca <{ i32, [4 x i8], %struct.S16_a8 }>, align 8
// CHECK: %[[PAY16:.*]] = getelementptr inbounds nuw i8, ptr %[[TEMP16]], i{{32|64}} 8
// CHECK: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %[[PAY16]], i32 noundef 8, i{{32|64}} noundef 16)
struct S16_a8 direct_load_s16(_Atomic(struct S16_a8) *p) {
  return *p;
}

// CHECK-LABEL: define dso_local void @direct_store_s3(
// CHECK: call void @_Atomic_lock_and_store(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 4, i{{32|64}} noundef 3)
void direct_store_s3(_Atomic(struct S3) *p, struct S3 v) {
  *p = v;
}

// Using the result of assignment to a locked _Atomic(struct) must evaluate into
// a padded atomic temp and copy out the unpadded payload into the return slot.
// CHECK-LABEL: define dso_local {{.*}}@assign_ret_s16(
// CHECK: %[[ATEMP:.*]] = alloca <{ i32, [4 x i8], %struct.S16_a8 }>, align 8
// CHECK: call void @_Atomic_lock_and_store(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 8, i{{32|64}} noundef 16)
struct S16_a8 assign_ret_s16(_Atomic(struct S16_a8) *a, struct S16_a8 n) {
  return (*a = n);
}

#ifdef __SIZEOF_INT128__
// Compound assignment and inc/dec on locked _Atomic(__int128) must use the
// VCRuntime CAS loop rather than raw atomicrmw on offset 0 or crashing.
// X64-LABEL: define dso_local void @i128_compound_add(
// X64-NOT: atomicrmw
// X64: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 16, i64 noundef 16)
// X64: call zeroext i1 @_Atomic_lock_and_compare_exchange_strong(ptr noundef %{{.*}}, ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 16, i64 noundef 16)
// ARM64-LABEL: define dso_local void @i128_compound_add(
// ARM64-NOT: atomicrmw
// ARM64: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 16, i64 noundef 16)
// ARM64: call i1 @_Atomic_lock_and_compare_exchange_strong(ptr noundef %{{.*}}, ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 16, i64 noundef 16)
void i128_compound_add(_Atomic(__int128) *a) {
  *a += 7;
}

// X64-LABEL: define dso_local void @i128_post_inc(
// X64-NOT: atomicrmw
// X64: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 16, i64 noundef 16)
// X64: call zeroext i1 @_Atomic_lock_and_compare_exchange_strong(ptr noundef %{{.*}}, ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 16, i64 noundef 16)
// ARM64-LABEL: define dso_local void @i128_post_inc(
// ARM64-NOT: atomicrmw
// ARM64: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 16, i64 noundef 16)
// ARM64: call i1 @_Atomic_lock_and_compare_exchange_strong(ptr noundef %{{.*}}, ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 16, i64 noundef 16)
void i128_post_inc(_Atomic(__int128) *a) {
  (*a)++;
}
#endif

// _Atomic(_Complex double) (16 bytes, align 8 -> spinlock @ 0, value @ 8).
// CHECK-LABEL: define dso_local {{.*}}@complex_load(
// CHECK: alloca <{ i32, [4 x i8], { double, double } }>, align 8
// CHECK: getelementptr inbounds nuw i8, ptr %{{.*}}, i{{32|64}} 8
// CHECK: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 8, i{{32|64}} noundef 16)
_Complex double complex_load(_Atomic(_Complex double) *p) {
  return *p;
}

// CHECK-LABEL: define dso_local void @complex_store(
// CHECK: call void @_Atomic_lock_and_store(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 8, i{{32|64}} noundef 16)
void complex_store(_Atomic(_Complex double) *p, _Complex double v) {
  *p = v;
}

// Lock-free scalar _Atomic(int) stays inline with no VCRuntime call.
// CHECK-LABEL: define dso_local i32 @lockfree_int(
// CHECK: store atomic i32 %{{.*}}, ptr %{{.*}} seq_cst, align 4
// CHECK: load atomic i32, ptr %{{.*}} seq_cst, align 4
int lockfree_int(_Atomic(int) *p, int v) {
  __c11_atomic_store(p, v, __ATOMIC_SEQ_CST);
  return __c11_atomic_load(p, __ATOMIC_SEQ_CST);
}

// Constant and runtime __c11_atomic_is_lock_free never emit __atomic_is_lock_free.
// CHECK-LABEL: define dso_local {{.*}}i1 @lf_const_16(
// CHECK: ret i1 false
_Bool lf_const_16(void) {
  return __c11_atomic_is_lock_free(16);
}

// CHECK-LABEL: define dso_local {{.*}}i1 @lf_runtime(
// CHECK: icmp uge i{{32|64}} %{{.*}}, 1
// CHECK: icmp ule i{{32|64}} %{{.*}}, 8
// CHECK: sub i{{32|64}} %{{.*}}, 1
// CHECK: and i{{32|64}}
// CHECK: icmp eq i{{32|64}} %{{.*}}, 0
// CHECK-NOT: __atomic_is_lock_free
_Bool lf_runtime(__SIZE_TYPE__ n) {
  return __c11_atomic_is_lock_free(n);
}

// Non-_Atomic GNU __atomic_load on a 16-byte struct is NOT treated as an MSVC
// locked _Atomic(T) (keeps inline 128-bit atomic on x64+cx16 / ARM64).
// X64-LABEL: define dso_local void @gnu_atomic_plain_s16(
// X64: load atomic i128, ptr %{{.*}} seq_cst, align 16
// ARM64-LABEL: define dso_local void @gnu_atomic_plain_s16(
// ARM64: load atomic i128, ptr %{{.*}} seq_cst, align 16
void gnu_atomic_plain_s16(struct Align16_S16 *p, struct Align16_S16 *out) {
  __atomic_load(p, out, __ATOMIC_SEQ_CST);
}

// Copying a locked _Atomic(T) aggregate directly into an unzeroed destination
// (local init, return-by-value, over-aligned payload) must zero the embedded
// spinlock (and any pre-payload padding) before calling _Atomic_lock_and_load.
// CHECK-LABEL: define dso_local {{.*}}i8 @copy_init_locked_s3(
// CHECK: call void @llvm.memset.p0.i{{32|64}}(ptr align 4 %{{.*}}, i8 0, i{{32|64}} 4, i1 false)
// CHECK: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 4, i{{32|64}} noundef 3)
u8 copy_init_locked_s3(_Atomic(struct S3) *pa) {
  _Atomic(struct S3) copy = *pa;
  struct S3 v = copy;
  return v.b[0];
}

// CHECK-LABEL: define dso_local void @copy_init_locked_al16(
// CHECK: call void @llvm.memset.p0.i{{32|64}}(ptr align 16 %{{.*}}, i8 0, i{{32|64}} 16, i1 false)
// CHECK: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 16, i{{32|64}} noundef 16)
void copy_init_locked_al16(_Atomic(struct Align16_S16) *pa, struct Align16_S16 *out) {
  _Atomic(struct Align16_S16) copy = *pa;
  *out = copy;
}

// CHECK-LABEL: define dso_local {{.*}}@ret_by_val_locked_s16(
// CHECK: call void @llvm.memset.p0.i{{32|64}}(ptr align 8 %{{.*}}, i8 0, i{{32|64}} 8, i1 false)
// CHECK: call void @_Atomic_lock_and_load(ptr noundef %{{.*}}, ptr noundef %{{.*}}, i32 noundef 8, i{{32|64}} noundef 16)
_Atomic(struct S16_a8) ret_by_val_locked_s16(_Atomic(struct S16_a8) *pa) {
  return *pa;
}

// Verify zero unresolved GNU __atomic_* libcalls are emitted anywhere for C11 atomics.
// X64-NOT: declare {{.*}}@__atomic_
// ARM64-NOT: declare {{.*}}@__atomic_
// X86-NOT: declare {{.*}}@__atomic_is_lock_free
// X86-NOT: declare {{.*}}@__atomic_load(
// X86-NOT: declare {{.*}}@__atomic_store(
// X86-NOT: declare {{.*}}@__atomic_exchange(
// X86-NOT: declare {{.*}}@__atomic_compare_exchange(
