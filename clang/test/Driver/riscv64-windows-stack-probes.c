// REQUIRES: riscv-registered-target
// RISC-V Windows probes stack allocations with __chkstk, not inline
// -fstack-clash-protection probes.
// RUN: %clang --target=riscv64-pc-windows-msvc -### -c %s 2>&1 | FileCheck %s --check-prefix=DRV
// RUN: %clang --target=riscv64-w64-windows-gnu -### -c %s 2>&1 | FileCheck %s --check-prefix=DRV
// RUN: %clang --target=riscv64-w64-windows-gnu -S -emit-llvm %s -o - | FileCheck %s --check-prefix=PROBE
// RUN: %clang --target=riscv64-pc-windows-msvc -S -emit-llvm %s -o - | FileCheck %s --check-prefix=PROBE
// RUN: %clang --target=riscv64-w64-windows-gnu -mno-stack-arg-probe -mstack-arg-probe -S -emit-llvm %s -o - | FileCheck %s --check-prefix=PROBE
// RUN: %clang --target=riscv64-w64-windows-gnu -mno-stack-arg-probe -S -emit-llvm %s -o - | FileCheck %s --check-prefix=NO-PROBE
// RUN: %clang --target=riscv64-w64-windows-gnu -mstack-arg-probe -mno-stack-arg-probe -S -emit-llvm %s -o - | FileCheck %s --check-prefix=NO-PROBE
// RUN: %clang --target=riscv64-pc-windows-msvc -mno-stack-arg-probe -S -emit-llvm %s -o - | FileCheck %s --check-prefix=NO-PROBE
// RUN: %clang --target=riscv64-w64-windows-gnu -mstack-probe-size=2048 -S -emit-llvm %s -o - | FileCheck %s --check-prefixes=PROBE,SIZE
// RUN: %clang --target=riscv64-pc-windows-msvc -mstack-probe-size=2048 -S -emit-llvm %s -o - | FileCheck %s --check-prefixes=PROBE,SIZE
// RUN: %clang --target=riscv64-w64-windows-gnu -march=rv64gc -mabi=lp64 -O2 -S %s -o - | FileCheck %s --check-prefix=ASM
// RUN: %clang --target=riscv64-w64-windows-gnu -march=rv64gc -mabi=lp64 -mno-stack-arg-probe -O2 -S %s -o - | FileCheck %s --check-prefix=ASM-NO-PROBE
// RUN: %clang --target=riscv64-w64-windows-gnu -march=rv64gc -mabi=lp64 -O2 -c %s -o %t.obj

// DRV-NOT: "-fstack-clash-protection"
// PROBE-NOT: "probe-stack"
// PROBE-NOT: "no-stack-arg-probe"
// SIZE: "stack-probe-size"="2048"
// NO-PROBE-NOT: "probe-stack"
// NO-PROBE: "no-stack-arg-probe"

extern void use(void *);

// __chkstk probes the stack and allocates the frame (or alloca) itself.
// ASM-LABEL: fixed:
// ASM: lui t1, 16
// ASM: call t0, __chkstk
// ASM: call use
// ASM-NO-PROBE-LABEL: fixed:
// ASM-NO-PROBE-NOT: __chkstk
// ASM-NO-PROBE: call use
void fixed(void) {
  char buffer[65536];
  use(buffer);
}

// ASM-LABEL: dynamic:
// ASM: call t0, __chkstk
// ASM: call use
// ASM-NO-PROBE-LABEL: dynamic:
// ASM-NO-PROBE-NOT: __chkstk
// ASM-NO-PROBE: call use
void dynamic(unsigned long long size) {
  use(__builtin_alloca(size));
}
