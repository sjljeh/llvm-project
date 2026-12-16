; RUN: llc -mtriple=arm64ec-pc-windows-msvc -filetype=asm -o - %s | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=arm64ec-pc-windows-msvc -filetype=obj -o %t.obj %s
; RUN: llvm-readobj --sections --symbols --coff-directives %t.obj | FileCheck %s --check-prefix=OBJ

define weak_odr dso_local i32 @gen_exit(i32 %a, double %b) #0 {
entry:
  ret i32 0
}

define weak_odr dso_local i32 @gen_entry(i32 %a, double %b) #1 {
entry:
  ret i32 0
}

define weak_odr dso_local dllexport i32 @exp_entry(i32 %x) #1 {
entry:
  ret i32 0
}

define weak_odr dso_local i32 @"?method@S@@QEAAHN@Z"(ptr %this, double %d) #1 {
entry:
  ret i32 0
}

define weak_odr dso_local i32 @both_entry_and_called(i32 %x) #1 {
entry:
  ret i32 0
}

define dso_local i32 @caller(i32 %x) {
entry:
  %r = call i32 @both_entry_and_called(i32 %x)
  ret i32 %r
}

declare i32 @__CxxFrameHandler3(...)

define weak_odr dso_local i32 @with_hp_and_eh(i32 %x) #2 personality ptr @__CxxFrameHandler3 {
entry:
  ret i32 %x
}

attributes #0 = { noinline "arm64ec-generate-thunk"="exit" }
attributes #1 = { noinline "arm64ec-generate-thunk"="entry" }
attributes #2 = { hybrid_patchable noinline "arm64ec-generate-thunk"="exit" }

; Standalone thunk prototypes must not emit bodies for #gen_exit, #gen_entry, etc.
; ASM-NOT: "#gen_exit":
; ASM-NOT: "#gen_entry":
; ASM-NOT: "#exp_entry":
; ASM-NOT: "?method@S@@$$hQEAAHN@Z":
; ASM-NOT: "#both_entry_and_called":
; ASM-NOT: "#with_hp_and_eh":

; Exit thunk emits #gen_exit$exit_thunk + $iexit_thunk$cdecl$i8$i8d + weak anti-deps.
; ASM-LABEL: "#gen_exit$exit_thunk":
; ASM:       .weak_anti_dep gen_exit
; ASM-NEXT:  gen_exit = "#gen_exit"
; ASM-NEXT:  .weak_anti_dep "#gen_exit"
; ASM-NEXT:  "#gen_exit" = "#gen_exit$exit_thunk"

; Entry thunk emits #gen_entry$entry_thunk + mutual weak anti-deps.
; ASM-LABEL: "#gen_entry$entry_thunk":
; ASM:       .weak_anti_dep gen_entry
; ASM-NEXT:  gen_entry = "#gen_entry"
; ASM-NEXT:  .weak_anti_dep "#gen_entry"
; ASM-NEXT:  "#gen_entry" = gen_entry

; C++ method entry thunk inserts $entry_thunk before first '@'.
; ASM-LABEL: "?method$entry_thunk@S@@$$hQEAAHN@Z":
; ASM:       .weak_anti_dep "?method@S@@QEAAHN@Z"
; ASM-NEXT:  "?method@S@@QEAAHN@Z" = "?method@S@@$$hQEAAHN@Z"
; ASM-NEXT:  .weak_anti_dep "?method@S@@$$hQEAAHN@Z"
; ASM-NEXT:  "?method@S@@$$hQEAAHN@Z" = "?method@S@@QEAAHN@Z"

; Hybrid symbol map (.hybmp$x) entries.
; ASM:       .section .hybmp$x,"yi"
; ASM-DAG:   .symidx "#gen_exit$exit_thunk"
; ASM-DAG:   .symidx "#gen_entry$entry_thunk"
; ASM-DAG:   .symidx "#exp_entry$entry_thunk"
; ASM-DAG:   .symidx "?method$entry_thunk@S@@$$hQEAAHN@Z"
; ASM-DAG:   .symidx "#both_entry_and_called$entry_thunk"
; ASM-DAG:   .symidx "#both_entry_and_called$exit_thunk"
; ASM-DAG:   .symidx "#with_hp_and_eh$exit_thunk"

; dllexport transfers to the generated thunk with EXPORTAS.
; OBJ: Directive(s): {{.*}}/EXPORT:"#exp_entry$entry_thunk,EXPORTAS,exp_entry$entry_thunk"
