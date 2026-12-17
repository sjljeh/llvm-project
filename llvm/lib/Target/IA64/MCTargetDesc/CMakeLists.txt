add_llvm_component_library(LLVMIA64Desc
  IA64AsmBackend.cpp
  IA64ELFObjectWriter.cpp
  IA64ELFStreamer.cpp
  IA64InstPrinter.cpp
  IA64MCAsmInfo.cpp
  IA64MCChecker.cpp
  IA64MCCodeEmitter.cpp
  IA64MCTargetDesc.cpp
  IA64TargetStreamer.cpp
  IA64WinCOFFObjectWriter.cpp
  IA64WinCOFFStreamer.cpp

  LINK_COMPONENTS
  IA64Info
  MC
  Support
  TargetParser

  ADD_TO_COMPONENT
  IA64
  )
