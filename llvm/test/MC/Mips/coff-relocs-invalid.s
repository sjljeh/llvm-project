# Verify MIPS Windows COFF rejects 16-bit symbol data (.short -> REFHALF writes
# the high 16 bits, not low 16 bits) and 32-bit GP-relative data (.gpword ->
# IMAGE_REL_MIPS_GPREL is a 16-bit instruction immediate, not 32-bit data).
# RUN: not llvm-mc -triple=mipsel-pc-windows-msvc -filetype=obj %s -o /dev/null 2>&1 \
# RUN:   | FileCheck %s

    .data
    .short half_sym
    .gpword gp_word_sym

# CHECK: error: unsupported relocation type
# CHECK: .short half_sym
# CHECK: error: unsupported relocation type
# CHECK: .gpword gp_word_sym
