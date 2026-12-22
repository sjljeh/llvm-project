// REQUIRES: x86-registered-target
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -std=c++17 -fms-compatibility-version=19 -fasm-blocks -fms-extensions -fms-compatibility -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=IR
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -std=c++17 -fms-compatibility-version=19 -fasm-blocks -fms-extensions -fms-compatibility -O0 -S %s -o - | FileCheck %s --check-prefix=ASM
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -std=c++17 -fms-compatibility-version=19 -fasm-blocks -fms-extensions -fms-compatibility -DX64_ONLY -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=IR64

#ifdef X64_ONLY
extern "C" void test_x64_fadd_default(void *p) {
  __asm {
    mov rbx, p
    fadd [rbx]
    push [rbx]
  }
}
// IR64-LABEL: define dso_local void @test_x64_fadd_default(
// IR64: fadd dword ptr [rbx]
// IR64: push [rbx]
#else

// 1. push offset <label> uses the same internal label prefix as the label definition.
extern "C" void test_push_offset_label(void) {
  __asm {
    push 8
    push offset resume
    retf
    resume:
  }
}
// IR-LABEL: define dso_local void @test_push_offset_label()
// IR: call void asm sideeffect inteldialect "push $$8\0A\09push offset L__MSASMLABEL_.${:uid}__resume\0A\09retf\0A\09L__MSASMLABEL_.${:uid}__resume:"
// ASM-LABEL: _test_push_offset_label:
// ASM: pushl $L__MSASMLABEL_.0__resume
// ASM: L__MSASMLABEL_.0__resume:

// 2. Incomplete extern array operand infers element size from its element type.
extern "C" unsigned long KiBugCheckData[];
extern "C" void test_incomplete_extern_array(void) {
  __asm {
    rcr KiBugCheckData[4], 8
  }
}
// IR-LABEL: define dso_local void @test_incomplete_extern_array()
// IR: call void asm sideeffect inteldialect "rcr dword ptr $0[$$4], $$8", "=*m,~{flags},~{dirflag},~{fpsr},~{flags}"(ptr elementtype([0 x i32]) @KiBugCheckData)
// ASM-LABEL: _test_incomplete_extern_array:
// ASM: rcrl $8, _KiBugCheckData+4

// 3. Many local struct-member operands do not exhaust registers at -O0.
struct Context {
  unsigned long ContextFlags;
  unsigned long Eax, Ecx, Edx, Ebx, Esi, Edi;
  unsigned short SegSs, SegCs, SegDs, SegEs, SegFs, SegGs;
  unsigned long EFlags;
};
extern "C" void use_ctx(Context *);
extern "C" void test_context_capture_o0(void) {
  Context ContextRecord;
  __asm {
    mov dword ptr [ContextRecord.Eax  ], eax
    mov dword ptr [ContextRecord.Ecx  ], ecx
    mov dword ptr [ContextRecord.Edx  ], edx
    mov dword ptr [ContextRecord.Ebx  ], ebx
    mov dword ptr [ContextRecord.Esi  ], esi
    mov dword ptr [ContextRecord.Edi  ], edi
    mov word ptr  [ContextRecord.SegSs], ss
    mov word ptr  [ContextRecord.SegCs], cs
    mov word ptr  [ContextRecord.SegDs], ds
    mov word ptr  [ContextRecord.SegEs], es
    mov word ptr  [ContextRecord.SegFs], fs
    mov word ptr  [ContextRecord.SegGs], gs
    pushfd
    pop [ContextRecord.EFlags]
  }
  use_ctx(&ContextRecord);
}
// ASM-LABEL: _test_context_capture_o0:
// ASM: movl %eax,
// ASM: movw %gs,
// ASM: pushfl
// ASM: popl

// 4. Size specifier inside brackets and wide character literals.
extern "C" void test_bracket_size_and_wchar(unsigned short *Buf, unsigned long *Arr) {
  __asm {
    mov ebx, Buf
    mov esi, Arr
    xor eax, eax
    cmp [word ptr ebx], L'\\'
    cmp [word ptr ebx], L':'
    mov ax, [word ptr ebx]
    cmp ax, L'\\'
    mov [dword ptr esi+eax], 0xffffffff
    xor eax, [dword ptr ebx+eax*4]
    cmp fs:[word ptr ebx], 0
  }
}
// IR-LABEL: define dso_local void @test_bracket_size_and_wchar(
// IR: cmp word ptr [ebx], $$92
// IR: cmp word ptr [ebx], $$58
// IR: mov ax, word ptr [ebx]
// IR: cmp ax, $$92
// IR: mov dword ptr [esi + eax], $$4294967295
// IR: xor eax, dword ptr [ebx + eax * $$4]
// IR: cmp word ptr fs:[ebx], $$0

// 5. Pointer-variable member offsets, anonymous struct fields, and unqualified .Field.
struct VCB {
  unsigned long Pad;
  unsigned long PartitionMaps;
  struct {
    unsigned long AnonBits;
  };
};
struct DIR_INDEX_HDR {
  unsigned long FrameCount;
  unsigned long UniqueLastFrameCount;
};
extern "C" void test_ptr_var_and_unqual_dot(VCB *Vcb, DIR_INDEX_HDR *Hdr) {
  __asm {
    mov ebx, Vcb
    mov edx, [ebx]Vcb.PartitionMaps
    mov ecx, [ebx]Vcb.AnonBits
    mov ebx, Hdr
    mov edx, [ebx]Hdr.FrameCount
    cmp eax, [ebx].UniqueLastFrameCount
  }
}
// IR-LABEL: define dso_local void @test_ptr_var_and_unqual_dot(
// IR: mov edx, [ebx + $$4]
// IR: mov ecx, [ebx + $$8]
// IR: mov edx, [ebx]
// IR: cmp eax, [ebx + $$4]

// 6. Implicit memory operand size defaults (byte for ALU, dword for push/pop/x87).
extern "C" void test_implicit_mem_size(long long *p) {
  __asm {
    mov ebx, p
    adc [ebx+4], 0
    push [ebx]
    pop [ebx]
    fadd [ebx]
  }
}
// IR-LABEL: define dso_local void @test_implicit_mem_size(
// IR: adc byte ptr [ebx + $$4], $$0
// IR: push [ebx]
// IR: pop [ebx]
// IR: fadd dword ptr [ebx]

// 7. C labels (including Label:;) interleaved between single-line __asm statements.
extern "C" int test_c_labels_between_asm(void *Buf, unsigned int Len) {
  int RC = 0;
  __asm push ecx
  __asm push edi
  __asm mov ecx, Len
  __asm mov edi, Buf
  __asm xor eax, eax
  __asm shr ecx, 2
  __asm repe scasd
  __asm jne short not_all_zeros
  __asm mov RC, 1
not_all_zeros:
  __asm pop edi
  __asm pop ecx

  __asm xor ecx, ecx
While_1:
  __asm cmp ecx, 4
  __asm jae EO_While
  __asm inc ecx
  __asm jmp While_1
EO_While:;
  __asm nop
  return RC;
}
// IR-LABEL: define dso_local i32 @test_c_labels_between_asm(
// IR: jne L__MSASMLABEL_.${:uid}__not_all_zeros
// IR: L__MSASMLABEL_.${:uid}__not_all_zeros:
// IR: L__MSASMLABEL_.${:uid}__While_1:
// IR: jae L__MSASMLABEL_.${:uid}__EO_While
// IR: jmp L__MSASMLABEL_.${:uid}__While_1
// IR: L__MSASMLABEL_.${:uid}__EO_While:

// 8. SIZE / TYPE / LENGTH operators on type names (typedefs, C++ structs,
//    qualified names, array/pointer typedefs, and builtin scalar types).
typedef struct _UDFPartMap {
  unsigned short PartitionNum;
  unsigned short Pad;
  unsigned long PartitionRoot;
  unsigned long Extra[3];
} UDFPartMap, *PUDFPartMap;

typedef int Arr4[4];
namespace NS {
struct Inner {
  char buf[12];
};
} // namespace NS

extern "C" void test_size_type_length_typename(void) {
  int arr[4];
  (void)arr;
  __asm {
    add ebx, size UDFPartMap
    add ebx, Size UDFPartMap * 2
    mov eax, type UDFPartMap
    mov eax, length UDFPartMap
    mov eax, size PUDFPartMap
    mov eax, size Arr4
    mov eax, type Arr4
    mov eax, length Arr4
    mov eax, size NS::Inner
    mov eax, type int
    mov eax, type double
    mov eax, size arr
    mov eax, type arr
    mov eax, length arr
  }
}
// IR-LABEL: define dso_local void @test_size_type_length_typename()
// IR: add ebx, $$20
// IR: add ebx, $$40
// IR: mov eax, $$20
// IR: mov eax, $$1
// IR: mov eax, $$4
// IR: mov eax, $$16
// IR: mov eax, $$16
// IR: mov eax, $$1
// IR: mov eax, $$12
// IR: mov eax, $$4
// IR: mov eax, $$8
// IR: mov eax, $$16
// IR: mov eax, $$4
// IR: mov eax, $$4

// 9. Segment-prefixed unsized memory operands place the size directive before
//    the segment override.
extern "C" void test_seg_unsized_mem(void) {
  __asm {
    adc fs:[ebx+4], 0
  }
}
// IR-LABEL: define dso_local void @test_seg_unsized_mem()
// IR: adc byte ptr fs:[ebx + $$4], $$0

// 10. Unbraced control-flow substatements do not absorb following single-line
//     __asm statements or labels, and C goto labels are not absorbed.
extern "C" int test_if_and_goto_labels(int cond) {
  int r = 0;
  if (cond)
    __asm mov r, 1
done_if:
  __asm add r, 10

  if (cond)
    goto skip_c;
  __asm mov r, 2
skip_c:
  __asm add r, 20

  __asm mov r, 3
again_c:
  __asm add r, 30
  if (r < 30)
    goto again_c;
  return r;
}
// IR-LABEL: define dso_local i32 @test_if_and_goto_labels(
// IR: if.then:
// IR: call i32 asm sideeffect inteldialect "mov dword ptr $0, $$1"
// IR: br label %if.end
// IR: if.end:
// IR: done_if:
// IR: call i32 asm sideeffect inteldialect "add dword ptr $0, $$10"
// IR: skip_c:
// IR: call i32 asm sideeffect inteldialect "add dword ptr $0, $$20\0A\09mov dword ptr $1, $$3"
// IR: again_c:
// IR: call i32 asm sideeffect inteldialect "add dword ptr $0, $$30"

// 11. Unrelated function-local structs do not shadow or conflict with global
//     unqualified .Field lookup, and inherited C++ base fields compute exact
//     base + member offsets.
extern "C" void unrelated_local_struct(void) {
  struct LocalOnly {
    int Pad[10];
    int GlobalUniqueField;
  };
  LocalOnly l = {};
  (void)l;
}
struct GlobalOwner {
  int Pad;
  int GlobalUniqueField;
};
struct BaseA { int a; };
struct BaseB {
  int pad;
  int bval;
  struct { int banon; };
};
struct DerivedAB : BaseA, BaseB { int d; };

extern "C" void test_scoped_field_and_base_offset(DerivedAB *p) {
  __asm {
    mov eax, [ebx].GlobalUniqueField
    mov ecx, [ebx]DerivedAB.bval
    mov edx, [ebx]DerivedAB.banon
    mov esi, [ebx]p.bval
  }
}
// IR-LABEL: define dso_local void @test_scoped_field_and_base_offset(
// IR: mov eax, [ebx + $$4]
// IR: mov ecx, [ebx + $$8]
// IR: mov edx, [ebx + $$12]
// IR: mov esi, [ebx + $$8]

// 12. SIZE / TYPE / LENGTH on Type.Field and additional builtin types.
struct WithArr {
  int pad[10];
  int arr[3];
};
extern "C" void test_type_field_and_builtins(void) {
  __asm {
    mov eax, size WithArr.arr
    mov eax, length WithArr.arr
    mov eax, type WithArr.arr
    mov eax, size char16_t
    mov eax, size char32_t
  }
}
// IR-LABEL: define dso_local void @test_type_field_and_builtins()
// IR: mov eax, $$12
// IR: mov eax, $$3
// IR: mov eax, $$4
// IR: mov eax, $$2
// IR: mov eax, $$4

// 13. Zero-sized incomplete array element must not divide by zero.
extern "C" int ZeroElemArr[][0];
extern "C" void test_zero_size_incomplete_array(void) {
  __asm {
    mov eax, ZeroElemArr
  }
}
// IR-LABEL: define dso_local void @test_zero_size_incomplete_array()
// IR: call void asm sideeffect inteldialect "mov eax, $0"
#endif
