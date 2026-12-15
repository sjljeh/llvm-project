// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -fms-compatibility-version=19.50 -fms-enum-encoding -std=c++20 -emit-llvm -o - %s | FileCheck %s --check-prefix=ENC
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -fms-compatibility-version=19.50 -std=c++20 -emit-llvm -o - %s | FileCheck %s --check-prefix=DEFAULT

enum Small { S_Neg = -1, S0 = 0, S1 = 1 };
enum class Scoped : unsigned short { A = 1 };

template <Small V> int foo() { return (int)V; }
template <Scoped V> int bar() { return (int)V; }

// ENC-DAG: define {{.*}}@"??$foo@$DW4Small@@0@@YAHXZ"()
// DEFAULT-DAG: define {{.*}}@"??$foo@$00@@YAHXZ"()
template int foo<S1>();

// ENC-DAG: define {{.*}}@"??$foo@$DW4Small@@A@@@YAHXZ"()
// DEFAULT-DAG: define {{.*}}@"??$foo@$0A@@@YAHXZ"()
template int foo<S0>();

// ENC-DAG: define {{.*}}@"??$foo@$DW4Small@@?0@@YAHXZ"()
// DEFAULT-DAG: define {{.*}}@"??$foo@$0?0@@YAHXZ"()
template int foo<S_Neg>();

// ENC-DAG: define {{.*}}@"??$bar@$DW4Scoped@@0@@YAHXZ"()
// DEFAULT-DAG: define {{.*}}@"??$bar@$00@@YAHXZ"()
template int bar<Scoped::A>();

template <auto V> int baz() { return (int)V; }

// ENC-DAG: define {{.*}}@"??$baz@$MW4Small@@DW41@0@@YAHXZ"()
// DEFAULT-DAG: define {{.*}}@"??$baz@$MW4Small@@00@@YAHXZ"()
template int baz<S1>();

// ENC-DAG: define {{.*}}@"??$baz@$MW4Scoped@@DW41@0@@YAHXZ"()
// DEFAULT-DAG: define {{.*}}@"??$baz@$MW4Scoped@@00@@YAHXZ"()
template int baz<Scoped::A>();

// ENC-DAG: define {{.*}}@"??$baz@$MW4Small@@DW41@?0@@YAHXZ"()
// DEFAULT-DAG: define {{.*}}@"??$baz@$MW4Small@@0?0@@YAHXZ"()
template int baz<S_Neg>();
