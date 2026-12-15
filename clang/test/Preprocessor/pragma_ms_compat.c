// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -Wunknown-pragmas -fsyntax-only -verify %s

#pragma execution_character_set("utf-8")
#pragma execution_character_set("UTF-8")
#pragma execution_character_set("latin1") // expected-warning {{only 'UTF-8' is supported}}

#pragma check_stack(off)
#pragma check_stack(on)
#pragma check_stack()
#pragma check_stack

#pragma file_hash("SHA256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")

const char *s = "hello";
