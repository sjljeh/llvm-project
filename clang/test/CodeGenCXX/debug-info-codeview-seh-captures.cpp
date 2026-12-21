// RUN: %clang_cc1 -triple x86_64-windows-msvc -fms-extensions -debug-info-kind=limited -gcodeview -emit-llvm %s -o - | FileCheck %s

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
    }
    return loc;
  }
};

int use(S *s, int x) { return s->filt_captures(x, x) + s->fin_captures(x); }

// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@filt_captures@S@@"
// CHECK-DAG: #dbg_declare(ptr %ref.addr, ![[FILT_REF:[0-9]+]], !DIExpression(),
// CHECK-DAG: #dbg_declare(ptr %param.addr, ![[FILT_PARAM:[0-9]+]], !DIExpression(),
// CHECK-DAG: #dbg_value(ptr %this, ![[FILT_THIS:[0-9]+]], !DIExpression(),
// CHECK-DAG: #dbg_declare(ptr %loc, ![[FILT_LOC:[0-9]+]], !DIExpression(),

// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@fin_captures@S@@"
// CHECK-DAG: #dbg_value(ptr %this, ![[FIN_THIS:[0-9]+]], !DIExpression(),
// CHECK-DAG: #dbg_declare(ptr %loc, ![[FIN_LOC:[0-9]+]], !DIExpression(),

// CHECK-DAG: ![[FILT_SP:[0-9]+]] = distinct !DISubprogram(name: "`S::filt_captures'::`1'::filt$0",
// CHECK-DAG: ![[FILT_LOC]] = !DILocalVariable(name: "loc", scope: ![[FILT_SP]],
// CHECK-DAG: ![[FILT_REF]] = !DILocalVariable(name: "ref", scope: ![[FILT_SP]],
// CHECK-DAG: ![[FILT_PARAM]] = !DILocalVariable(name: "param", scope: ![[FILT_SP]],
// CHECK-DAG: ![[FILT_THIS]] = !DILocalVariable(name: "this", scope: ![[FILT_SP]],{{.*}}flags: DIFlagArtificial | DIFlagObjectPointer)

// CHECK-DAG: ![[FIN_SP:[0-9]+]] = distinct !DISubprogram(name: "`S::fin_captures'::`1'::fin$0",
// CHECK-DAG: ![[FIN_LOC]] = !DILocalVariable(name: "loc", scope: ![[FIN_SP]],
// CHECK-DAG: ![[FIN_THIS]] = !DILocalVariable(name: "this", scope: ![[FIN_SP]],{{.*}}flags: DIFlagArtificial | DIFlagObjectPointer)
