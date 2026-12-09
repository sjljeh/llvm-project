// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -Wunknown-pragmas -fsyntax-only -verify %s

#pragma execution_character_set("utf-8")
#pragma execution_character_set("UTF-8")
#pragma execution_character_set("latin1") // expected-warning {{only 'UTF-8' is supported}}

#pragma check_stack(off)
#pragma check_stack(on)
#pragma check_stack()
#pragma check_stack

#pragma file_hash("SHA256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")

#pragma fp_contract(off)
#pragma fp_contract(on)
#pragma fp_contract(bogus) // expected-warning {{unexpected argument 'bogus' to '#pragma fp_contract'; expected 'on' or 'off'}}

const char *s = "hello";
