// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -Wunknown-pragmas -Werror -emit-llvm -o - %s | FileCheck %s

// CHECK-LABEL: define dso_local void @loop_test(
// CHECK: br label %for.cond, !llvm.loop ![[NOVEC_LOOP:[0-9]+]]
// CHECK: br label %for.cond{{[0-9]*}}, !llvm.loop ![[IVDEP_LOOP:[0-9]+]]
void loop_test(float *__restrict a, float *__restrict b, int n) {
#pragma loop(no_vector)
  for (int i = 0; i < n; ++i)
    a[i] = b[i] * 2.0f;

#pragma loop(ivdep)
  for (int i = 0; i < n; ++i)
    a[i] += b[i];

#pragma loop(hint_parallel(4))
  for (int i = 0; i < n; ++i)
    a[i] += 1.0f;
}

// CHECK-DAG: ![[WIDTH_1:[0-9]+]] = !{!"llvm.loop.vectorize.width", i32 1}
// CHECK-DAG: ![[SCALABLE_DISABLE:[0-9]+]] = !{!"llvm.loop.vectorize.scalable.disable"}
// CHECK-DAG: ![[PAR_MD:[0-9]+]] = !{!"llvm.loop.parallel_accesses", !{{[0-9]+}}}
// CHECK-DAG: ![[VEC_ENABLE:[0-9]+]] = !{!"llvm.loop.vectorize.enable"}
// CHECK-DAG: ![[NOVEC_LOOP]] = distinct !{![[NOVEC_LOOP]], {{.*}}![[WIDTH_1]], ![[SCALABLE_DISABLE]]{{.*}}}
// CHECK-DAG: ![[IVDEP_LOOP]] = distinct !{![[IVDEP_LOOP]], {{.*}}![[PAR_MD]], ![[VEC_ENABLE]]{{.*}}}
