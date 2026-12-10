add_llvm_component_library(LLVMAlphaAsmParser
  AlphaAsmParser.cpp

  LINK_COMPONENTS
  AlphaDesc
  AlphaInfo
  MC
  MCParser
  Support
  TargetParser

  ADD_TO_COMPONENT
  Alpha
  )
