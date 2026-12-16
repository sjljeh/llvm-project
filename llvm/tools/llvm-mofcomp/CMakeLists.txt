set(LLVM_LINK_COMPONENTS
  Object
  Option
  Support
  )

set(LLVM_TARGET_DEFINITIONS Opts.td)

llvm_tablegen(Opts.inc -gen-opt-parser-defs)
add_public_tablegen_target(MofcompOptsTableGen)

add_llvm_tool(llvm-mofcomp
  llvm-mofcomp.cpp
  DEPENDS
  MofcompOptsTableGen
  GENERATE_DRIVER
  )
