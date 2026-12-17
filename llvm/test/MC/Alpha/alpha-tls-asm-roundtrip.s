# REQUIRES: alpha-registered-target
# RUN: llvm-mc -triple=alpha-pc-windows-msvc %s | FileCheck %s --check-prefix=ASM
# RUN: llvm-mc -triple=alpha64-pc-windows-msvc %s | FileCheck %s --check-prefix=ASM
# RUN: llvm-mc -triple=alpha-pc-windows-msvc -filetype=obj %s -o %t32.obj
# RUN: llvm-readobj -r %t32.obj | FileCheck %s --check-prefix=OBJ
# RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %s -o %t64.obj
# RUN: llvm-readobj -r %t64.obj | FileCheck %s --check-prefix=OBJ

# ASM: ldah $0,tls_sym!secrelhi($1)
# ASM: lda $0,tls_sym!secrello($0)

# OBJ:      Section ({{[0-9]+}}) .text {
# OBJ-NEXT:   0x0 IMAGE_REL_ALPHA_SECRELHI tls_sym
# OBJ-NEXT:   0x0 IMAGE_REL_ALPHA_PAIR
# OBJ-NEXT:   0x4 IMAGE_REL_ALPHA_SECRELLO tls_sym
# OBJ-NEXT: }

        .text
        .globl get_tls
get_tls:
        ldah $0, tls_sym($1) !secrelhi
        lda $0, tls_sym($0) !secrello
        ldl $0, 0($0)
        ret
