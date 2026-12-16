set(LLVM_LINK_COMPONENTS
  Object
  Option
  Support
  )

set(LLVM_TARGET_DEFINITIONS Opts.td)

llvm_tablegen(Opts.inc -gen-opt-parser-defs)
add_public_tablegen_target(MdmergeOptsTableGen)

add_llvm_tool(llvm-mdmerge
  llvm-mdmerge.cpp
  DEPENDS
  MdmergeOptsTableGen
  GENERATE_DRIVER
  )
