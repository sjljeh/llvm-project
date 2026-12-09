set(LLVM_LINK_COMPONENTS
  Object
  Option
  Support
  )

set(LLVM_TARGET_DEFINITIONS Opts.td)

llvm_tablegen(Opts.inc -gen-opt-parser-defs)
add_public_tablegen_target(WinmdidlOptsTableGen)

add_llvm_tool(llvm-winmdidl
  llvm-winmdidl.cpp
  DEPENDS
  WinmdidlOptsTableGen
  GENERATE_DRIVER
  )
