add_llvm_component_group(IA64)

set(LLVM_TARGET_DEFINITIONS IA64.td)

llvm_tablegen(IA64GenRegisterInfo.inc -gen-register-info)
llvm_tablegen(IA64GenInstrInfo.inc -gen-instr-info)
llvm_tablegen(IA64GenSubtargetInfo.inc -gen-subtarget)
llvm_tablegen(IA64GenCallingConv.inc -gen-callingconv)
llvm_tablegen(IA64GenDAGISel.inc -gen-dag-isel)
llvm_tablegen(IA64GenAsmWriter.inc -gen-asm-writer)
llvm_tablegen(IA64GenAsmMatcher.inc -gen-asm-matcher)
llvm_tablegen(IA64GenMCCodeEmitter.inc -gen-emitter)
llvm_tablegen(IA64GenDisassemblerTables.inc -gen-disassembler)
llvm_tablegen(IA64GenSearchableTables.inc -gen-searchable-tables)
llvm_tablegen(IA64GenDFAPacketizer.inc -gen-dfa-packetizer)
add_public_tablegen_target(IA64CommonTableGen)

add_llvm_target(IA64CodeGen
  IA64AsmPrinter.cpp
  IA64CodeGenPassBuilder.cpp
  IA64ExpandPseudo.cpp
  IA64FrameLowering.cpp
  IA64ISelDAGToDAG.cpp
  IA64ISelLowering.cpp
  IA64InstrInfo.cpp
  IA64MCInstLower.cpp
  IA64OptExt.cpp
  IA64PipelinerExpander.cpp
  IA64PostIncFold.cpp
  IA64PrepareIfCvt.cpp
  IA64RecoveryEmitter.cpp
  IA64RegisterInfo.cpp
  IA64SIMDOpt.cpp
  IA64ScratchRegRenamer.cpp
  IA64Subtarget.cpp
  IA64TargetMachine.cpp
  IA64TargetObjectFile.cpp
  IA64VLIWBundlerScheduler.cpp
  IA64VLIWCFGOpt.cpp
  IA64VLIWCommon.cpp
  IA64VLIWCycles.cpp
  IA64VLIWDependencyDAG.cpp
  IA64VLIWDispersal.cpp
  IA64VLIWGlobalHoist.cpp
  IA64VLIWPostBundle.cpp

  LINK_COMPONENTS
  Analysis
  AsmPrinter
  CodeGen
  CodeGenTypes
  Core
  IA64Desc
  IA64Info
  MC
  Passes
  SelectionDAG
  Support
  Target
  TargetParser
  TransformUtils

  ADD_TO_COMPONENT
  IA64
  )

add_subdirectory(AsmParser)
add_subdirectory(Disassembler)
add_subdirectory(MCTargetDesc)
add_subdirectory(TargetInfo)
