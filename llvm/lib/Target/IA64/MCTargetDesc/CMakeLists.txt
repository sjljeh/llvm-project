add_llvm_component_library(LLVMIA64Desc
  IA64MCAsmInfo.cpp
  IA64MCTargetDesc.cpp

  LINK_COMPONENTS
  IA64Info
  MC
  Support
  TargetParser

  ADD_TO_COMPONENT
  IA64
  )
