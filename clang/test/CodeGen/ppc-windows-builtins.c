// RUN: %clang_cc1 -triple powerpcle-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple powerpcle-pc-windows-msvc -fms-extensions -target-cpu 750 -dM -E %s | FileCheck %s --check-prefix=MACRO750
// RUN: %clang_cc1 -triple powerpcle-pc-windows-msvc -fms-extensions -DERROR -fsyntax-only -verify %s

// MACRO750: #define _M_PPC 604

unsigned __gregister_get(unsigned const regnum);
void __gregister_set(unsigned const regnum, unsigned value);
unsigned __sregister_get(unsigned const regnum);
void __sregister_set(unsigned const regnum, unsigned value);

struct _TEB;
struct _TEB *nt_current_teb(void) {
  return (struct _TEB *)__gregister_get(13);
}
// CHECK-LABEL: define dso_local ptr @nt_current_teb()
// CHECK: call i32 @llvm.read_register.i32(metadata ![[R13:[0-9]+]])
// CHECK: inttoptr i32 {{.*}} to ptr

void set_teb_reg(unsigned v) {
  __gregister_set(13, v);
}
// CHECK-LABEL: define dso_local void @set_teb_reg(i32 noundef %v)
// CHECK: call void @llvm.write_register.i32(metadata ![[R13]], i32 {{.*}})

unsigned read_spr_pvr(void) {
  return __sregister_get(287);
}
// CHECK-LABEL: define dso_local i32 @read_spr_pvr()
// CHECK: call i32 asm sideeffect "mfspr $0, 287", "=r"()

void write_spr_ctr(unsigned v) {
  __sregister_set(9, v);
}
// CHECK-LABEL: define dso_local void @write_spr_ctr(i32 noundef %v)
// CHECK: call void asm sideeffect "mtspr 9, $0", "r"(i32 {{.*}})

// CHECK: ![[R13]] = !{!"r13"}

#ifdef ERROR
unsigned bad_greg(unsigned n) {
  return __gregister_get(n); // expected-error {{argument to '__gregister_get' must be a constant integer}}
}
#endif
