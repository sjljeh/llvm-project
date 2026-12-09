set(LLVM_LINK_COMPONENTS
  BinaryFormat
  Object
  Option
  Support
  )

set(LLVM_TARGET_DEFINITIONS Opts.td)

llvm_tablegen(Opts.inc -gen-opt-parser-defs)
add_public_tablegen_target(EditBinOptsTableGen)

add_llvm_tool(llvm-editbin
  llvm-editbin.cpp
  DEPENDS
  EditBinOptsTableGen
  GENERATE_DRIVER
  )
