set(LLVM_LINK_COMPONENTS
  Object
  Option
  Support
  )

set(LLVM_TARGET_DEFINITIONS Opts.td)

llvm_tablegen(Opts.inc -gen-opt-parser-defs)
add_public_tablegen_target(MidlOptsTableGen)

add_llvm_tool(llvm-midl
  llvm-midl.cpp
  MIDLParser.cpp
  MIDLTypeLayout.cpp
  MIDLHeaderEmitter.cpp
  MIDLProxyEmitter.cpp
  MIDLTypeLibEmitter.cpp
  MIDLWinMDEmitter.cpp
  DEPENDS
  MidlOptsTableGen
  GENERATE_DRIVER
  )
