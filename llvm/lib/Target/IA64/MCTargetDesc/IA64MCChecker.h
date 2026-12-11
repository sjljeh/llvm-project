//===-- IA64MCChecker.h - IA-64 Dependency Violation Checker ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Clean-room architectural Dependency Violation (DV) checker for the Intel
// Itanium (IA-64) architecture (Intel Itanium Architecture SDM, Vol. 3, Ch. 5).
//
// Shared by IA64AsmParser (.explicit DV diagnostics and .auto stop-bit
// insertion) and the post-RA CodeGen stop-bit insertion pass.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64MCCHECKER_H
#define LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64MCCHECKER_H

#include "IA64BaseInfo.h"
#include "llvm/ADT/SmallVector.h"
#include <array>
#include <cstdint>
#include <string>
#include <utility>

namespace llvm {

class MCInst;
class MCInstrInfo;

/// Architectural Dependency Violation (DV) checker for IA-64 instruction
/// groups. Tracks per-group reads/writes across GR, FR, PR, BR, AR, CR, PSR,
/// CFM, UNAT, FPSR, and serialization state (srlz.d / srlz.i), along with
/// predicate relations (.pred.rel) and placement constraints (FIRST/LAST/SLOT2).
class IA64MCChecker {
public:
  /// Predicate combiner class for parallel compares (SDM Vol. 3, Table 5-2).
  enum class PredWriteKind : uint8_t {
    None = 0,
    Normal, // Standard conditional or unconditional (.unc) compare / mov pr
    And,    // Parallel .and / .andcm writer (WAW: NONE with same And writers)
    Or      // Parallel .or / .orcm writer (WAW: NONE with same Or writers)
  };

  /// Metadata recorded for each active write to a register within the current
  /// instruction group. Multiple writes can coexist when guarded by mutually
  /// exclusive qualifying predicates or matching parallel compare combiners.
  struct WriteRecord {
    uint8_t QP = 0;               // Qualifying predicate (0..63)
    bool IsUncond = false;        // Writes even when QP == 0 (.unc/frcpa/frsqrta)
    bool IsCheckLoadData = false; // Check-load destination reg (RAW: NONE)
    bool IsIntPredWriter = false; // Int cmp/tbit/tnat/tf (RAW: NONE to br)
    bool IsFPPredWriter = false;  // FP fcmp/fclass/frcpa/frsqrta (RAW: IMPLIEDF)
    bool IsMovToBR = false;       // mov bX = rY (RAW: NONE to indirect br)
    bool IsMovToPFS = false;      // mov ar.pfs = rY (RAW: NONE to br.ret)
    bool IsCall = false;          // br.call / brl.call (WAW: NONE on BR/PFS/CFM/RSE)
    bool IsRet = false;           // br.ret (WAW: NONE with call/ret on CFM/RSE)
    bool IsAlloc = false;         // alloc (RAW: NONE to CFM readers)
    bool IsSt8Spill = false;      // st8.spill (WAW: NONE with st8.spill on UNAT)
    bool IsFPArithFlags = false;  // Sticky FPSR.sfX.flags OR write (WAW: NONE)
    PredWriteKind PredKind = PredWriteKind::None;
  };

  IA64MCChecker() = default;

  /// Configure Itanium 1 (Merced) microarchitectural ALAT same-group rules.
  void setItanium1(bool Enable) { IsItanium1 = Enable; }

  /// Reset per-instruction-group hazard tracking at a stop bit (`;;`).
  /// Updates multi-group serialization tracking for `srlz.d` and `srlz.i`.
  void resetGroup();

  /// Reset all group, serialization, and predicate-relation state (e.g., at
  /// procedure boundaries, labels, or section switches).
  void resetAll();

  /// Record `.pred.rel "mutex", P1, P2`: P1 and P2 cannot both be 1 (1..63).
  void addPredMutex(unsigned P1, unsigned P2);

  /// Record `.pred.rel "imply", P1, P2`: P1 == 1 implies P2 == 1 (1..63).
  void addPredImply(unsigned P1, unsigned P2);

  /// Clear all predicate relations (`.pred.rel "clear"`).
  void clearPredRelations();

  /// Clear all predicate relations referencing predicate \p P (1..63).
  void clearPredRelationsFor(unsigned P);

  /// Return true if predicates \p P1 and \p P2 (1..63) are known mutually
  /// exclusive.
  bool arePredsMutex(unsigned P1, unsigned P2) const;

  /// Return true if predicate \p P1 implies predicate \p P2 (1..63).
  bool doesPredImply(unsigned P1, unsigned P2) const;

  /// Assert external data or instruction serialization
  /// (`.serialize.data` / `.serialize.instruction`).
  void noteDataSerialized();
  void noteInstrSerialized();

  /// Check whether placing \p MI in the current instruction group causes any
  /// architectural DV, serialization hazard, or group-placement violation.
  /// Any diagnostic messages are appended to \p Diags.
  /// Returns true if a stop bit (`;;`) is required before \p MI.
  /// Note: Callers should invoke checkSingleInstruction() separately for
  /// hard single-instruction architectural faults.
  bool checkInstruction(const MCInst &MI, const MCInstrInfo &MCII,
                        SmallVectorImpl<std::string> &Diags,
                        bool *UsedMutex = nullptr) const;

  /// Record \p MI's reads, writes, placement, and serialization effects into
  /// the current instruction group.
  void recordInstruction(const MCInst &MI, const MCInstrInfo &MCII);

  /// Return true if at least one instruction has been recorded in the current
  /// instruction group.
  bool hasInstructionsInGroup() const { return GroupInstCount > 0; }

  /// Return true if the previous instruction in the group had `PlaceLast`
  /// (requiring a stop bit before any following instruction).
  bool requiresStopAfterPrev() const { return PrevMustBeLast; }

  /// Validate single-instruction architectural faults that cannot be resolved
  /// by inserting a stop bit (e.g., `cmp` with `p1 == p2`, writing `r0`/`f0`/
  /// `f1`, `ldfp*` same-parity pair). Returns true if any fault was found.
  static bool checkSingleInstruction(const MCInst &MI, const MCInstrInfo &MCII,
                                     SmallVectorImpl<std::string> &Diags);

  /// Validate bundle-slot placement constraints (e.g., SLOT2-only counted and
  /// modulo-scheduled branches `br.cloop`/`ctop`/`cexit`/`wtop`/`wexit`).
  /// Returns true if a slot placement violation was found.
  static bool checkSlotPlacement(const MCInst &MI, const MCInstrInfo &MCII,
                                 unsigned SlotIdx,
                                 SmallVectorImpl<std::string> &Diags);

  /// Return true if \p MI is an architecturally privileged IA-64 instruction
  /// (Intel Itanium Architecture SDM, Vol. 2 / Vol. 3), used by `llvm-ias -N pi`.
  static bool isPrivilegedInstruction(const MCInst &MI,
                                      const MCInstrInfo &MCII);

  /// Return true if control register index \p CRIdx (0..127) is architecturally
  /// reserved (Intel Itanium Architecture SDM, Vol. 2, Table 3-2).
  static bool isReservedControlRegister(unsigned CRIdx);

  /// Return true if \p MI is a floating-point memory load (`ldf*` / `ldfp*`),
  /// used by `llvm-ias -f ldf_check`.
  static bool isFPLoadInstruction(const MCInst &MI, const MCInstrInfo &MCII);

private:
  using WriteList = SmallVector<WriteRecord, 2>;

  // Per-instruction-group active writers.
  std::array<WriteList, 128> GRWrites;
  std::array<WriteList, 128> FRWrites;
  std::array<WriteList, 64> PRWrites;
  std::array<WriteList, 8> BRWrites;
  std::array<WriteList, 128> ARWrites;
  std::array<WriteList, 128> CRWrites;

  // Fine-grained special-resource writers in current group.
  WriteList PSRWrites;
  WriteList PSRUMWrites;
  WriteList CFMWrites;
  WriteList RSEWrites;
  WriteList UNATWrites;
  std::array<WriteList, 4> FPSRControlWrites; // sf0..sf3
  std::array<WriteList, 4> FPSRFlagWrites;    // sf0..sf3
  WriteList GlobalPTCWrites;

  /// ALAT operation recorded in the current instruction group (SDM Vol. 3 Ch. 5).
  struct ALATRecord {
    uint8_t QP = 0;
    IA64::ALATKind Kind = IA64::ALAT_None;
    bool IsFP = false;
    uint8_t RegIdx = 0;
  };
  SmallVector<ALATRecord, 8> ALATGroupOps;
  bool IsItanium1 = false;

  // Per-group branch-reader tracking for the sole architectural WAR (PR63):
  // Bit q is set when a pr-readers-br branch with QP == q read PR63.
  uint64_t PR63BranchReaderQPMask = 0;

  // Group instruction counter and LAST-in-group tracking.
  unsigned GroupInstCount = 0;
  bool PrevMustBeLast = false;

  // Multi-group serialization state (SDM Vol. 3, Table 5-1):
  // - Data serialization: writer -> ;; -> srlz.d -> reader (same group ok).
  // - Instr serialization: writer -> ;; -> srlz.i -> ;; -> reader.
  bool DataSrlzPending = false;
  bool DataSrlzWrittenInCurGroup = false;
  bool InstrSrlzPending = false;
  bool InstrSrlzWrittenInCurGroup = false;
  bool SrlzISeenInCurGroup = false;

  // Predicate relation matrices (64x64 bitmasks; index 0 = p0 never mutex).
  std::array<uint64_t, 64> PredMutexMask = {};
  std::array<uint64_t, 64> PredImplyMask = {};

  // Predicate relations established by compares in the current instruction
  // group; deferred until resetGroup() (`;;`) so in-group compares never
  // falsely assert mutex between prior old-value readers and new-value readers.
  SmallVector<std::pair<uint8_t, uint8_t>, 4> PendingPredMutex;
  SmallVector<std::pair<uint8_t, uint8_t>, 4> PendingPredImply;

  void invalidateGroupWriteQPs(uint64_t PredMask);

  bool isWriteMutexWith(const WriteRecord &W, uint8_t CurQP, bool CurIsUncond,
                        bool *UsedMutex = nullptr) const;
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64MCCHECKER_H
