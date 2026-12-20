// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fms-compatibility -target-cpu pentium -target-feature -sse -target-feature -sse2 -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=THUNK
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fms-compatibility -target-cpu pentium4 -target-feature +sse -target-feature +sse2 -O2 -emit-llvm %s -o - | FileCheck %s --check-prefix=INLINE

unsigned int _mm_getcsr(void);
void _mm_setcsr(unsigned int);
void _mm_sfence(void);
void _mm_lfence(void);
void _mm_mfence(void);
void _mm_clflush(void const *);
void _mm_prefetch(char const *, int);

unsigned int test_getcsr(void) { return _mm_getcsr(); }
void test_setcsr(unsigned int v) { _mm_setcsr(v); }
void test_sfence(void) { _mm_sfence(); }
void test_lfence(void) { _mm_lfence(); }
void test_mfence(void) { _mm_mfence(); }
void test_clflush(const void *p) { _mm_clflush(p); }
void test_prefetch(const char *p) { _mm_prefetch(p, 0); _mm_prefetch(p, 1); }

// THUNK: define dso_local i32 @test_getcsr() local_unnamed_addr #[[CALLER:[0-9]+]]
// THUNK: call i32 @__clang_msvc_intrin_thunk_mm_getcsr_sse_
// THUNK: define dso_local void @test_setcsr(i32 noundef %v) local_unnamed_addr #[[CALLER]]
// THUNK: call void @__clang_msvc_intrin_thunk_mm_setcsr_sse_
// THUNK: define dso_local void @test_sfence() local_unnamed_addr #[[CALLER]]
// THUNK: call void @__clang_msvc_intrin_thunk_mm_sfence_sse_
// THUNK: define dso_local void @test_lfence() local_unnamed_addr #[[CALLER]]
// THUNK: call void @__clang_msvc_intrin_thunk_mm_lfence_sse2_
// THUNK: define dso_local void @test_mfence() local_unnamed_addr #[[CALLER]]
// THUNK: call void @__clang_msvc_intrin_thunk_mm_mfence_sse2_
// THUNK: define dso_local void @test_clflush(ptr noundef %p) local_unnamed_addr #[[CALLER]]
// THUNK: call void @__clang_msvc_intrin_thunk_mm_clflush_sse2_
// THUNK: define dso_local void @test_prefetch(ptr noundef %p) local_unnamed_addr #[[CALLER]]
// THUNK: call void @__clang_msvc_intrin_thunk_mm_prefetch_0_sse_
// THUNK: call void @__clang_msvc_intrin_thunk_mm_prefetch_1_sse_
// THUNK-DAG: attributes #[[CALLER]] = { {{.*}}"target-features"="{{[^"]*}}-sse,{{[^"]*}}-sse2{{[^"]*}}"{{.*}} }

// INLINE-LABEL: define dso_local i32 @test_getcsr()
// INLINE: call void @llvm.x86.sse.stmxcsr
// INLINE-NOT: __clang_msvc_intrin_thunk_
// INLINE-LABEL: define dso_local void @test_setcsr(i32 noundef %v)
// INLINE: call void @llvm.x86.sse.ldmxcsr
// INLINE-LABEL: define dso_local void @test_sfence()
// INLINE: call void @llvm.x86.sse.sfence()
// INLINE-LABEL: define dso_local void @test_lfence()
// INLINE: call void @llvm.x86.sse2.lfence()
// INLINE-LABEL: define dso_local void @test_mfence()
// INLINE: call void @llvm.x86.sse2.mfence()
// INLINE-LABEL: define dso_local void @test_clflush(ptr noundef %p)
// INLINE: call void @llvm.x86.sse2.clflush(ptr %p)
// INLINE-LABEL: define dso_local void @test_prefetch(ptr {{.*}}%p)
// INLINE: call void @llvm.prefetch.p0(ptr %p, i32 0, i32 0, i32 1)
// INLINE: call void @llvm.prefetch.p0(ptr %p, i32 0, i32 1, i32 1)
