// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -cfguard -mspeculative-load-hardening -emit-llvm %s -o - | FileCheck %s

void (*fp)(void);

// CHECK: define dso_local void @suppressed_fn() #[[SUPP:[0-9]+]]
__declspec(guard(suppress)) void suppressed_fn(void) {}

// Both guard(suppress) and guard(nocf) on the same function must both take effect.
// CHECK: define dso_local void @both_same() #[[SUPP]]
// CHECK: call void %{{.*}}() #[[NOCF_CALL:[0-9]+]]
__declspec(guard(suppress)) __declspec(guard(nocf)) void both_same(void) {
  (*fp)();
}

// Redeclaration merging: guard(suppress) on decl + guard(nocf) on def.
__declspec(guard(suppress)) void both_redecl(void);
// CHECK: define dso_local void @both_redecl() #[[SUPP]]
// CHECK: call void %{{.*}}() #[[NOCF_CALL]]
__declspec(guard(nocf)) void both_redecl(void) {
  (*fp)();
}

// __declspec(spectre(nomitigation)) must disable speculative_load_hardening.
// CHECK: define dso_local void @spectre_off() #[[NOSLH:[0-9]+]]
__declspec(spectre(nomitigation)) void spectre_off(void) {}

// CHECK: define dso_local void @normal_fn() #[[NORMAL:[0-9]+]]
void normal_fn(void) {}

// CHECK-DAG: attributes #[[SUPP]] = { {{.*}}speculative_load_hardening{{.*}}"guard_suppress"{{.*}} }
// CHECK-DAG: attributes #[[NOSLH]] = { {{.*}} }
// CHECK-NOT: attributes #[[NOSLH]] = { {{.*}}speculative_load_hardening{{.*}} }
// CHECK-DAG: attributes #[[NORMAL]] = { {{.*}}speculative_load_hardening{{.*}} }
// CHECK-DAG: attributes #[[NOCF_CALL]] = { {{.*}}"guard_nocf"{{.*}} }
