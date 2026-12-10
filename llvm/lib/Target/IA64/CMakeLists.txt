add_llvm_component_group(IA64)

set(LLVM_TARGET_DEFINITIONS IA64.td)

llvm_tablegen(IA64GenRegisterInfo.inc -gen-register-info)
llvm_tablegen(IA64GenInstrInfo.inc -gen-instr-info)
llvm_tablegen(IA64GenSubtargetInfo.inc -gen-subtarget)
add_public_tablegen_target(IA64CommonTableGen)

add_llvm_target(IA64CodeGen
  IA64TargetMachine.cpp

  LINK_COMPONENTS
  CodeGen
  Core
  IA64Desc
  IA64Info
  MC
  Support
  Target
  TargetParser

  ADD_TO_COMPONENT
  IA64
  )

add_subdirectory(TargetInfo)
add_subdirectory(MCTargetDesc)
