set(LLVM_LINK_COMPONENTS
  AllTargetsAsmParsers
  AllTargetsDescs
  AllTargetsInfos
  MC
  MCParser
  Option
  Support
  TargetParser
  )

set(LLVM_TARGET_DEFINITIONS Opts.td)

llvm_tablegen(Opts.inc -gen-opt-parser-defs)
add_public_tablegen_target(ArmAsmTableGen)

add_llvm_tool(llvm-armasm
  llvm-armasm.cpp
  DEPENDS
  ArmAsmTableGen
  GENERATE_DRIVER
  )

add_llvm_tool_symlink(llvm-armasm64 llvm-armasm)
