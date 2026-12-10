add_llvm_component_group(Alpha)

set(LLVM_TARGET_DEFINITIONS Alpha.td)

llvm_tablegen(AlphaGenRegisterInfo.inc -gen-register-info)
llvm_tablegen(AlphaGenInstrInfo.inc -gen-instr-info)
llvm_tablegen(AlphaGenSubtargetInfo.inc -gen-subtarget)
llvm_tablegen(AlphaGenAsmWriter.inc -gen-asm-writer)
llvm_tablegen(AlphaGenAsmMatcher.inc -gen-asm-matcher)
llvm_tablegen(AlphaGenMCCodeEmitter.inc -gen-emitter)
llvm_tablegen(AlphaGenDisassemblerTables.inc -gen-disassembler)
llvm_tablegen(AlphaGenCallingConv.inc -gen-callingconv)
llvm_tablegen(AlphaGenDAGISel.inc -gen-dag-isel)
add_public_tablegen_target(AlphaCommonTableGen)

set(LLVM_OPTIONAL_SOURCES
  AlphaAsmPrinter.cpp
  AlphaBranchSelector.cpp
  AlphaCodeGenPassBuilder.cpp
  AlphaExpandPseudo.cpp
  AlphaFrameLowering.cpp
  AlphaInstrInfo.cpp
  AlphaISelDAGToDAG.cpp
  AlphaISelLowering.cpp
  AlphaLLRP.cpp
  AlphaNTUWRuleTracker.cpp
  AlphaRegisterInfo.cpp
  AlphaSelectionDAGInfo.cpp
  AlphaSubtarget.cpp
  AlphaTrapShadow.cpp
  AlphaWinEHState.cpp
  )

add_llvm_target(AlphaCodeGen
  AlphaAsmPrinter.cpp
  AlphaBranchSelector.cpp
  AlphaCodeGenPassBuilder.cpp
  AlphaExpandPseudo.cpp
  AlphaFrameLowering.cpp
  AlphaInstrInfo.cpp
  AlphaISelDAGToDAG.cpp
  AlphaISelLowering.cpp
  AlphaLLRP.cpp
  AlphaNTUWRuleTracker.cpp
  AlphaRegisterInfo.cpp
  AlphaSelectionDAGInfo.cpp
  AlphaSubtarget.cpp
  AlphaTargetMachine.cpp
  AlphaTrapShadow.cpp
  AlphaWinEHState.cpp

  LINK_COMPONENTS
  AlphaDesc
  AlphaInfo
  Analysis
  AsmPrinter
  CodeGen
  CodeGenTypes
  Core
  MC
  Passes
  SelectionDAG
  Support
  Target
  TargetParser

  ADD_TO_COMPONENT
  Alpha
  )

add_subdirectory(AsmParser)
add_subdirectory(Disassembler)
add_subdirectory(TargetInfo)
add_subdirectory(MCTargetDesc)
