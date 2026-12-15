# Verify AArch64 '.inst' is rejected inside GNU '.struct'.
# RUN: not llvm-mc -triple=aarch64-unknown-linux-gnu -filetype=obj %s -o /dev/null 2>&1 | FileCheck %s

# CHECK: error: directive '.inst' is not allowed in '.struct'

.text
.byte 1
.struct 0
.inst 0
