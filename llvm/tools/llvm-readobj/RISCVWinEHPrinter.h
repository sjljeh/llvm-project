//===-- RISCVWinEHPrinter.h - Windows on RISC-V64 EH Printer ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_READOBJ_RISCVWINEHPRINTER_H
#define LLVM_TOOLS_LLVM_READOBJ_RISCVWINEHPRINTER_H

#include "llvm/ADT/DenseMap.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ScopedPrinter.h"
#include <string>

namespace llvm {
namespace RISCV {
namespace WinEH {

class Decoder {
  ScopedPrinter &SW;
  DenseMap<uint64_t, std::string> PERvaToName;
  DenseMap<uint64_t, std::string> PEIatRvaToName;

  void populatePESymbolMap(const object::COFFObjectFile &COFF);
  StringRef lookupPEName(uint64_t RVA) const;
  std::string resolvePEHandlerName(const object::COFFObjectFile &COFF,
                                   uint64_t HandlerRVA) const;

  Error dumpProcedureData(const object::COFFObjectFile &COFF,
                          const object::SectionRef &Section);
  Error dumpProcedureDataRange(const object::COFFObjectFile &COFF,
                               const object::SectionRef &Section,
                               uint64_t BeginOffset, uint64_t ByteSize);
  bool dumpPackedEntry(const object::COFFObjectFile &COFF,
                       const object::SectionRef &Section, uint64_t Offset,
                       uint32_t BeginRVA, uint32_t UnwindData);
  bool dumpUnpackedEntry(const object::COFFObjectFile &COFF,
                         const object::SectionRef &Section, uint64_t Offset,
                         uint32_t BeginRVA, uint32_t UnwindData);
  bool dumpXDataRecord(const object::COFFObjectFile &COFF,
                       const object::SectionRef &Section, uint64_t Offset);
  bool decodeOpcodes(ArrayRef<uint8_t> Opcodes, unsigned StartIdx,
                     bool IsPrologue, bool &SawEndChain);

public:
  explicit Decoder(ScopedPrinter &Printer) : SW(Printer) {}
  Error dumpProcedureData(const object::COFFObjectFile &COFF);
};

} // namespace WinEH
} // namespace RISCV
} // namespace llvm

#endif
