// REQUIRES: x86-registered-target
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fasm-blocks -fms-extensions -fms-compatibility -fsyntax-only -verify %s

struct IncompleteElem; // expected-note 2 {{forward declaration of 'IncompleteElem'}}
extern IncompleteElem BadArr[];

void test_incomplete_elem_array(void) {
  __asm {
    mov eax, BadArr[4] // expected-error {{asm operand has incomplete type 'IncompleteElem'}} expected-error {{use of undeclared label 'BadArr'}}
  }
  __asm {
    mov eax, size IncompleteElem // expected-error {{asm operand has incomplete type 'IncompleteElem'}} expected-error {{unable to lookup expression}} expected-error {{use of undeclared label 'IncompleteElem'}}
  }
}

struct A { int Pad; int DupField; };
struct B { int Pad; int DupField; };

void test_ambiguous_unqualified_field(void *p) {
  __asm {
    mov ebx, p
    mov eax, [ebx].DupField // expected-error {{Unable to lookup field reference!}}
  }
}

void helper_with_local_struct(void) {
  struct HiddenLocal {
    int OnlyInOtherFunc;
  };
  HiddenLocal h = {0};
  (void)h;
}

struct WithBitfield {
  unsigned bf : 3;
};

struct TypeFieldHost {
  int pad[10];
  int arr[3];
};

void test_negative_lookups(void) {
  int Size = 4;
  (void)Size;
  __asm {
    mov eax, [ebx].OnlyInOtherFunc // expected-error {{Unable to lookup field reference!}}
  }
  __asm {
    mov eax, [ebx]WithBitfield.bf // expected-error {{Unable to lookup field reference!}}
  }
  __asm {
    mov eax, size TypeFieldHost.nonexistent_field_xyz // expected-error {{unable to lookup expression}} expected-error {{use of undeclared label 'TypeFieldHost.nonexistent_field_xyz'}}
  }
  __asm {
    mov eax, Size // expected-error {{expected identifier after operator}}
  }
}
