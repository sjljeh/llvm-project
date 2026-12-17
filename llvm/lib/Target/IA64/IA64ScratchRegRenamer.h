//===-- IA64ScratchRegRenamer.h - Post-RA Scratch Reg Renamer ---*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Post-RA, post-pseudo-expansion local volatile scratch GR and FR live-range
// renamer for Intel Itanium (IA-64). Runs immediately before RegionDAG
// construction inside IA64VLIWBundlerScheduler to shatter WAR/WAW
// anti-dependencies caused by repeated reuse of low volatile scratch registers
// (r14..r17, f6..f15) at zero RSE sof and zero callee-save cost.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64SCRATCHREGRENAMER_H
#define LLVM_LIB_TARGET_IA64_IA64SCRATCHREGRENAMER_H

namespace llvm {

class IA64InstrInfo;
class IA64Subtarget;
class MachineBasicBlock;
class MachineFunction;
class MachineRegisterInfo;
class TargetRegisterInfo;

/// Rename basic-block-local volatile scratch GR and FR live ranges across all
/// blocks in \p MF (or a single \p MBB) to eliminate WAR/WAW anti-dependencies
/// inside scheduling regions before EPIC DAG construction.
///
/// Respects reserved registers (-ia64-fixed-range, +reserve-f32-f127), rotating
/// software-pipelined loops (br.ctop / br.wtop), ALAT/control-speculation
/// register tags, tied operands, register-class constraints (e.g. GR0_3),
/// FrameSetup/FrameDestroy unwind boundaries, calls, returns, inline asm, and
/// live-out values.
bool renameIA64LocalScratchRegs(MachineBasicBlock &MBB,
                                const IA64InstrInfo &TII,
                                const TargetRegisterInfo &TRI,
                                const MachineRegisterInfo &MRI,
                                bool AllowHighFRs);

/// Return true if \p MF permits renaming into high volatile FRs (f32..f127).
/// Returns false when high FRs are reserved (+reserve-f32-f127) or when the
/// function contains modulo-scheduled rotating loops (br.ctop / br.wtop).
bool canRenameIA64HighFRs(const MachineFunction &MF, const IA64Subtarget &STI);

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64SCRATCHREGRENAMER_H
