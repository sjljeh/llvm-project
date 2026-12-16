// RUN: %clang_cc1 -triple thumbv7-windows-msvc -std=c++20 -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM32
// RUN: %clang_cc1 -triple thumbv7-windows-msvc -std=c++20 -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM32-ABI23
// RUN: %clang_cc1 -triple aarch64-windows-msvc -std=c++20 -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM64
// RUN: %clang_cc1 -triple aarch64-windows-msvc -std=c++20 -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM64-ABI23

struct Empty {};

extern "C" {

struct ValidHFA {
  double a, b;
};
void arg_valid_hfa(ValidHFA s) {}
// ARM32: define dso_local arm_aapcs_vfpcc void @arg_valid_hfa(%struct.ValidHFA %{{.*}})
// ARM64: define dso_local void @arg_valid_hfa([2 x double] %{{.*}})

struct EmptyBase : Empty {
  double a, b;
};
void arg_empty_base(EmptyBase s) {}
// ARM32: define dso_local arm_aapcs_vfpcc void @arg_empty_base([2 x i64] %{{.*}})
// ARM64: define dso_local void @arg_empty_base([2 x i64] %{{.*}})

struct NoUniqueAddressEmpty {
  [[msvc::no_unique_address]] Empty e;
  double a, b;
};
void arg_nua_empty(NoUniqueAddressEmpty s) {}
// ARM32: define dso_local arm_aapcs_vfpcc void @arg_nua_empty([2 x i64] %{{.*}})
// ARM32-ABI23: define dso_local arm_aapcs_vfpcc void @arg_nua_empty(%struct.NoUniqueAddressEmpty %{{.*}})
// ARM64: define dso_local void @arg_nua_empty([2 x i64] %{{.*}})
// ARM64-ABI23: define dso_local void @arg_nua_empty([2 x double] %{{.*}})

struct AnonUnion {
  union {
    double a;
    double b;
  };
  double c;
};
void arg_anon_union(AnonUnion s) {}
// ARM32: define dso_local arm_aapcs_vfpcc void @arg_anon_union([2 x i64] %{{.*}})
// ARM64: define dso_local void @arg_anon_union([2 x i64] %{{.*}})

struct AnonStruct {
  struct {
    double a;
  };
  double b;
};
void arg_anon_struct(AnonStruct s) {}
// ARM32: define dso_local arm_aapcs_vfpcc void @arg_anon_struct([2 x i64] %{{.*}})
// ARM64: define dso_local void @arg_anon_struct([2 x i64] %{{.*}})

struct DeletedDefaultCtor {
  double a, b;
  DeletedDefaultCtor() = delete;
};
void arg_deleted_default_ctor(DeletedDefaultCtor s) {}
// ARM32: define dso_local arm_aapcs_vfpcc void @arg_deleted_default_ctor([2 x i64] %{{.*}})
// ARM64: define dso_local void @arg_deleted_default_ctor([2 x i64] %{{.*}})

struct DeletedCopyAssign {
  double a, b;
  DeletedCopyAssign &operator=(const DeletedCopyAssign &) = delete;
};
void arg_deleted_copy_assign(DeletedCopyAssign s) {}
// ARM32: define dso_local arm_aapcs_vfpcc void @arg_deleted_copy_assign([2 x i64] %{{.*}})
// ARM64: define dso_local void @arg_deleted_copy_assign([2 x i64] %{{.*}})

}
