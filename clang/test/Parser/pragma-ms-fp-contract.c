// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -Wunknown-pragmas -fsyntax-only -verify %s

#pragma fp_contract(off)
#pragma fp_contract(on)
#pragma fp_contract(bogus) // expected-warning {{unexpected argument 'bogus' to '#pragma fp_contract'; expected 'on' or 'off'}}
#pragma fp_contract // expected-warning {{missing '(' after '#pragma fp_contract' - ignoring}}
#pragma fp_contract(on // expected-warning {{missing ')' after '#pragma fp_contract' - ignoring}}
#pragma fp_contract(on) extra // expected-warning {{extra tokens at end of '#pragma fp_contract' - ignored}}
