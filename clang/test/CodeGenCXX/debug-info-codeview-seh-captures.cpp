// REQUIRES: x86-registered-target
// RUN: %clang_cc1 -triple x86_64-windows-msvc -fms-extensions -debug-info-kind=limited -gcodeview -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-windows-msvc -fms-extensions -debug-info-kind=limited -gcodeview -emit-obj %s -o %t.obj
// RUN: llvm-readobj --codeview %t.obj | FileCheck %s --check-prefix=CV

extern "C" void may_throw(int);

struct S {
  int m;
  int filt_captures(int &ref, int param) {
    int loc = param + m;
    __try {
      may_throw(loc);
    } __except (ref == param && m == loc ? 1 : 0) {
      loc = 0;
    }
    return loc;
  }
  int fin_captures(int param) {
    int loc = param;
    __try {
      may_throw(loc);
    } __finally {
      may_throw(m + loc);
      may_throw(0);
    }
    return loc;
  }
};

struct A { int a; virtual void fa() {} };
struct B { int b; virtual void fb() {} };
struct C : A, B {
  int c;
  void fb() override;
};
void C::fb() {
  __try {
    may_throw(c);
  } __finally {
    may_throw(c);
  }
}

int use(S *s, C *c, int x) {
  int r = s->filt_captures(x, x) + s->fin_captures(x);
  c->fb();
  return r;
}

// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@fb@C@@"
// CHECK-DAG: %seh.this.addr = alloca ptr
// CHECK-DAG: #dbg_declare(ptr %seh.this.addr, ![[MI_THIS:[0-9]+]], !DIExpression(),

// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@filt_captures@S@@"
// CHECK-DAG: %seh.this.addr = alloca ptr
// CHECK-DAG: #dbg_declare(ptr %ref.addr, ![[FILT_REF:[0-9]+]], !DIExpression(),
// CHECK-DAG: #dbg_declare(ptr %param.addr, ![[FILT_PARAM:[0-9]+]], !DIExpression(),
// CHECK-DAG: #dbg_declare(ptr %seh.this.addr, ![[FILT_THIS:[0-9]+]], !DIExpression(),
// CHECK-DAG: #dbg_declare(ptr %loc, ![[FILT_LOC:[0-9]+]], !DIExpression(),

// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@fin_captures@S@@"
// CHECK-DAG: %seh.this.addr = alloca ptr
// CHECK-DAG: #dbg_declare(ptr %seh.this.addr, ![[FIN_THIS:[0-9]+]], !DIExpression(),
// CHECK-DAG: #dbg_declare(ptr %loc, ![[FIN_LOC:[0-9]+]], !DIExpression(),

// CHECK-DAG: ![[FILT_SP:[0-9]+]] = distinct !DISubprogram(name: "`S::filt_captures'::`1'::filt$0",
// CHECK-DAG: ![[FILT_LOC]] = !DILocalVariable(name: "loc", scope: ![[FILT_SP]],
// CHECK-DAG: ![[FILT_REF]] = !DILocalVariable(name: "ref", scope: ![[FILT_SP]],
// CHECK-DAG: ![[FILT_PARAM]] = !DILocalVariable(name: "param", scope: ![[FILT_SP]],
// CHECK-DAG: ![[FILT_THIS]] = !DILocalVariable(name: "this", scope: ![[FILT_SP]],{{.*}}flags: DIFlagArtificial | DIFlagObjectPointer)

// CHECK-DAG: ![[FIN_SP:[0-9]+]] = distinct !DISubprogram(name: "`S::fin_captures'::`1'::fin$0",
// CHECK-DAG: ![[FIN_LOC]] = !DILocalVariable(name: "loc", scope: ![[FIN_SP]],
// CHECK-DAG: ![[FIN_THIS]] = !DILocalVariable(name: "this", scope: ![[FIN_SP]],{{.*}}flags: DIFlagArtificial | DIFlagObjectPointer)

// CHECK-DAG: ![[MI_SP:[0-9]+]] = distinct !DISubprogram(name: "`C::fb'::`1'::fin$0",
// CHECK-DAG: ![[MI_THIS]] = !DILocalVariable(name: "this", scope: ![[MI_SP]],{{.*}}flags: DIFlagArtificial | DIFlagObjectPointer)

// CV: DisplayName: `C::fb'::`1'::fin$0
// CV: VarName: this
// CV-NEXT: }
// CV-NEXT: DefRangeFramePointerRelSym {
// CV: DisplayName: `S::filt_captures'::`1'::filt$0
// CV: VarName: this
// CV-NEXT: }
// CV-NEXT: DefRangeFramePointerRelSym {
// CV: DisplayName: `S::fin_captures'::`1'::fin$0
// CV: VarName: this
// CV-NEXT: }
// CV-NEXT: DefRangeFramePointerRelSym {
