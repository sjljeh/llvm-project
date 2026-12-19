set(LLVM_LINK_COMPONENTS
  AllTargetsAsmParsers
  AllTargetsDescs
  AllTargetsInfos
  MC
  MCParser
  Support
  TargetParser
  )

add_llvm_tool(llvm-ias
  llvm-ias.cpp
  GENERATE_DRIVER
  )
