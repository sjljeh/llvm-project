// RUN: %clang_cc1 -triple x86_64-windows-msvc -fms-extensions -debug-info-kind=limited -gcodeview -emit-llvm %s -o - | FileCheck %s

extern "C" void may_throw(int);

extern "C" int extc_seh(int a) {
  __try {
    may_throw(a);
  } __except (a == 1 ? 1 : 0) {
    a = 0;
  }
  return a;
}

extern "C" int extc_fin(int a) {
  __try {
    may_throw(a);
  } __finally {
    may_throw(a);
  }
  return a;
}

namespace ns {
struct S {
  int mem_seh(int a) {
    __try {
      may_throw(a);
    } __except (a == 1 ? 1 : 0) {
      a = 0;
    }
    return a;
  }
  ~S() {
    __try {
      may_throw(0);
    } __finally {
      may_throw(1);
    }
  }
};
} // namespace ns

namespace {
int anon_seh(int a) {
  __try {
    may_throw(a);
  } __except (a == 1 ? 1 : 0) {
    a = 0;
  }
  return a;
}
} // namespace

template <typename T>
T tmpl_seh(T a) {
  __try {
    may_throw((int)a);
  } __except (a == 1 ? 1 : 0) {
    a = 0;
  }
  return a;
}

int main(int argc, char **argv) {
  ns::S s;
  int r = s.mem_seh(argc) + anon_seh(argc) + tmpl_seh<int>(argc);
  __try {
    may_throw(r);
  } __except (argc == 1 ? 1 : 0) {
    r = 0;
  }
  return r;
}

// CHECK-DAG: distinct !DISubprogram(name: "extc_seh$filt$0", linkageName: "?filt$0@0@extc_seh@@",
// CHECK-DAG: distinct !DISubprogram(name: "extc_fin$fin$0", linkageName: "?fin$0@0@extc_fin@@",
// CHECK-DAG: distinct !DISubprogram(name: "main$filt$0", linkageName: "?filt$0@0@main@@",
// CHECK-DAG: distinct !DISubprogram(name: "`ns::S::mem_seh'::`1'::filt$0", linkageName: "?filt$0@0@mem_seh@S@ns@@",
// CHECK-DAG: distinct !DISubprogram(name: "`ns::S::~S'::`1'::fin$0", linkageName: "?fin$0@0@?1S@ns@@",
// CHECK-DAG: distinct !DISubprogram(name: "``anonymous namespace'::anon_seh'::`1'::filt$0", linkageName: "?filt$0@0@anon_seh@?A{{[^@]+}}@@",
// CHECK-DAG: distinct !DISubprogram(name: "`tmpl_seh<int>'::`1'::filt$0", linkageName: "?filt$0@0@?$tmpl_seh@H@@",
