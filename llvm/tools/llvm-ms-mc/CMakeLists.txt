set(LLVM_LINK_COMPONENTS
  Option
  Support
  )

set(LLVM_TARGET_DEFINITIONS Opts.td)

llvm_tablegen(Opts.inc -gen-opt-parser-defs)
add_public_tablegen_target(MsMcOptsTableGen)

add_llvm_tool(llvm-ms-mc
  llvm-ms-mc.cpp
  ManifestCompiler.cpp
  McUtils.cpp
  DEPENDS
  MsMcOptsTableGen
  GENERATE_DRIVER
  )
