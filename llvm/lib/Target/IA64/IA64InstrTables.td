//===-- IA64InstrTables.td - Declarative IA-64 Tables ------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Declarative SearchableTables (GenericTable) driving speculative load mapping,
// post-increment addressing conversion, 5-bit bundle template selection, and
// microarchitectural dispersal limits across Itanium 1..9500 (Poulson).
//
//===----------------------------------------------------------------------===//

include "llvm/TableGen/SearchableTable.td"

//===----------------------------------------------------------------------===//
// 1. Base Load <-> Speculative Load / ALAT Check-Load Mapping
//===----------------------------------------------------------------------===//

class IA64SpecLoadEntry<Instruction base, Instruction lds, Instruction lda,
                        Instruction ldsa, Instruction ldcClr,
                        Instruction ldcNc> {
  Instruction Base = base;
  Instruction ControlSpec = lds;
  Instruction DataSpec = lda;
  Instruction ControlDataSpec = ldsa;
  Instruction CheckClr = ldcClr;
  Instruction CheckNC = ldcNc;
}

def IA64SpecLoadMap : GenericTable {
  let FilterClass = "IA64SpecLoadEntry";
  let CppTypeName = "SpecLoadEntry";
  let Fields = ["Base", "ControlSpec", "DataSpec", "ControlDataSpec",
                "CheckClr", "CheckNC"];
  let PrimaryKey = ["Base"];
  let PrimaryKeyName = "lookupSpecLoadByBase";
  let PrimaryKeyEarlyOut = true;
}

def lookupSpecLoadByControlSpec : SearchIndex {
  let Table = IA64SpecLoadMap;
  let Key = ["ControlSpec"];
}

def lookupSpecLoadByDataSpec : SearchIndex {
  let Table = IA64SpecLoadMap;
  let Key = ["DataSpec"];
}

def lookupSpecLoadByControlDataSpec : SearchIndex {
  let Table = IA64SpecLoadMap;
  let Key = ["ControlDataSpec"];
}

def lookupSpecLoadByCheckClr : SearchIndex {
  let Table = IA64SpecLoadMap;
  let Key = ["CheckClr"];
}

multiclass IA64SpecLoadFamily<string pfx> {
  foreach sfx = ["", "_NT1", "_NTA",
                 "_REG", "_NT1_REG", "_NTA_REG",
                 "_IMM", "_NT1_IMM", "_NTA_IMM"] in {
    def : IA64SpecLoadEntry<
        !cast<Instruction>(pfx # sfx),
        !cast<Instruction>(pfx # "_S" # sfx),
        !cast<Instruction>(pfx # "_A" # sfx),
        !cast<Instruction>(pfx # "_SA" # sfx),
        !cast<Instruction>(pfx # "_C_CLR" # sfx),
        !cast<Instruction>(pfx # "_C_NC" # sfx)>;
  }
}

multiclass IA64SpecLoadPairFamily<string pfx> {
  foreach sfx = ["", "_NT1", "_NTA", "_INC", "_NT1_INC", "_NTA_INC"] in {
    def : IA64SpecLoadEntry<
        !cast<Instruction>(pfx # sfx),
        !cast<Instruction>(pfx # "_S" # sfx),
        !cast<Instruction>(pfx # "_A" # sfx),
        !cast<Instruction>(pfx # "_SA" # sfx),
        !cast<Instruction>(pfx # "_C_CLR" # sfx),
        !cast<Instruction>(pfx # "_C_NC" # sfx)>;
  }
}

defm : IA64SpecLoadFamily<"LD1">;
defm : IA64SpecLoadFamily<"LD2">;
defm : IA64SpecLoadFamily<"LD4">;
defm : IA64SpecLoadFamily<"LD8">;
defm : IA64SpecLoadFamily<"LDFE">;
defm : IA64SpecLoadFamily<"LDF8">;
defm : IA64SpecLoadFamily<"LDFS">;
defm : IA64SpecLoadFamily<"LDFD">;
defm : IA64SpecLoadPairFamily<"LDFP8">;
defm : IA64SpecLoadPairFamily<"LDFPS">;
defm : IA64SpecLoadPairFamily<"LDFPD">;

//===----------------------------------------------------------------------===//
// 2. Non-PostInc <-> Immediate / Register Post-Increment Mapping
//    (STOP is used as the sentinel when a form lacks a register post-inc op.)
//===----------------------------------------------------------------------===//

class IA64PostIncEntry<Instruction base, Instruction immInc,
                       Instruction regInc = STOP> {
  Instruction Base = base;
  Instruction ImmPostInc = immInc;
  Instruction RegPostInc = regInc;
}

def IA64PostIncMap : GenericTable {
  let FilterClass = "IA64PostIncEntry";
  let CppTypeName = "PostIncEntry";
  let Fields = ["Base", "ImmPostInc", "RegPostInc"];
  let PrimaryKey = ["Base"];
  let PrimaryKeyName = "lookupPostIncByBase";
  let PrimaryKeyEarlyOut = true;
}

multiclass IA64LoadPostIncFamily<string pfx> {
  foreach hint = ["", "_NT1", "_NTA"] in {
    def : IA64PostIncEntry<
        !cast<Instruction>(pfx # hint),
        !cast<Instruction>(pfx # hint # "_IMM"),
        !cast<Instruction>(pfx # hint # "_REG")>;
  }
}

multiclass IA64StorePostIncFamily<string pfx> {
  foreach hint = ["", "_NTA"] in {
    def : IA64PostIncEntry<
        !cast<Instruction>(pfx # hint),
        !cast<Instruction>(pfx # hint # "_IMM"),
        STOP>;
  }
}

foreach pfx = ["LD1", "LD2", "LD4", "LD8",
               "LD1_S", "LD2_S", "LD4_S", "LD8_S",
               "LD1_A", "LD2_A", "LD4_A", "LD8_A",
               "LD1_SA", "LD2_SA", "LD4_SA", "LD8_SA",
               "LD1_BIAS", "LD2_BIAS", "LD4_BIAS", "LD8_BIAS",
               "LD1_ACQ", "LD2_ACQ", "LD4_ACQ", "LD8_ACQ",
               "LD8_FILL",
               "LD1_C_CLR", "LD2_C_CLR", "LD4_C_CLR", "LD8_C_CLR",
               "LD1_C_NC", "LD2_C_NC", "LD4_C_NC", "LD8_C_NC",
               "LD1_C_CLR_ACQ", "LD2_C_CLR_ACQ", "LD4_C_CLR_ACQ", "LD8_C_CLR_ACQ",
               "LDFE", "LDF8", "LDFS", "LDFD",
               "LDFE_S", "LDF8_S", "LDFS_S", "LDFD_S",
               "LDFE_A", "LDF8_A", "LDFS_A", "LDFD_A",
               "LDFE_SA", "LDF8_SA", "LDFS_SA", "LDFD_SA",
               "LDF_FILL",
               "LDFE_C_CLR", "LDF8_C_CLR", "LDFS_C_CLR", "LDFD_C_CLR",
               "LDFE_C_NC", "LDF8_C_NC", "LDFS_C_NC", "LDFD_C_NC"] in {
  defm : IA64LoadPostIncFamily<pfx>;
}

foreach pfx = ["ST1", "ST2", "ST4", "ST8",
               "ST1_REL", "ST2_REL", "ST4_REL", "ST8_REL",
               "ST8_SPILL",
               "STFE", "STF8", "STFS", "STFD", "STF_SPILL"] in {
  defm : IA64StorePostIncFamily<pfx>;
}

multiclass IA64LFetchPostIncFamily<string pfx> {
  foreach hint = ["", "_NT1", "_NT2", "_NTA"] in {
    def : IA64PostIncEntry<
        !cast<Instruction>(pfx # hint),
        !cast<Instruction>(pfx # hint # "_IMM"),
        !cast<Instruction>(pfx # hint # "_REG")>;
  }
}

foreach pfx = ["LFETCH", "LFETCH_EXCL", "LFETCH_FAULT",
               "LFETCH_FAULT_EXCL"] in {
  defm : IA64LFetchPostIncFamily<pfx>;
}

//===----------------------------------------------------------------------===//
// 3. Valid 5-Bit Bundle Templates (SDM Vol. 3, Table 4-2)
//    Slot units match IA64::UnitKind (1=M, 2=I, 3=F, 4=B, 5=L, 6=X).
//    MidStopSlot: 0=None, 1=AfterSlot0 (.m;mi), 2=AfterSlot1 (.mi;i).
//===----------------------------------------------------------------------===//

class IA64TemplateEntry<bits<5> tmpl, bits<3> s0, bits<3> s1, bits<3> s2,
                        bits<2> midStop, bit endStop, bits<4> prio> {
  bits<5> Template = tmpl;
  bits<3> Slot0 = s0;
  bits<3> Slot1 = s1;
  bits<3> Slot2 = s2;
  bits<2> MidStopKind = midStop;
  bit EndStop = endStop;
  bits<4> Priority = prio;
}

def IA64TemplateTable : GenericTable {
  let FilterClass = "IA64TemplateEntry";
  let CppTypeName = "TemplateTableEntry";
  let Fields = ["Template", "Slot0", "Slot1", "Slot2",
                "MidStopKind", "EndStop", "Priority"];
  let PrimaryKey = ["Template"];
  let PrimaryKeyName = "lookupTemplateEntry";
  let PrimaryKeyEarlyOut = true;
}

// 24 architecturally valid 5-bit bundle templates (excluding the 8 reserved
// encodings 0x06, 0x07, 0x14, 0x15, 0x1A, 0x1B, 0x1E, 0x1F).
def : IA64TemplateEntry<0x00, 1, 2, 2, 0, 0, 2>;  // .mii
def : IA64TemplateEntry<0x01, 1, 2, 2, 0, 1, 2>;  // .mii;;
def : IA64TemplateEntry<0x02, 1, 2, 2, 2, 0, 11>; // .mi;i
def : IA64TemplateEntry<0x03, 1, 2, 2, 2, 1, 11>; // .mi;i;;
def : IA64TemplateEntry<0x04, 1, 5, 6, 0, 0, 9>;  // .mlx
def : IA64TemplateEntry<0x05, 1, 5, 6, 0, 1, 9>;  // .mlx;;
def : IA64TemplateEntry<0x08, 1, 1, 2, 0, 0, 1>;  // .mmi
def : IA64TemplateEntry<0x09, 1, 1, 2, 0, 1, 1>;  // .mmi;;
def : IA64TemplateEntry<0x0A, 1, 1, 2, 1, 0, 10>; // .m;mi
def : IA64TemplateEntry<0x0B, 1, 1, 2, 1, 1, 10>; // .m;mi;;
def : IA64TemplateEntry<0x0C, 1, 3, 2, 0, 0, 3>;  // .mfi
def : IA64TemplateEntry<0x0D, 1, 3, 2, 0, 1, 3>;  // .mfi;;
def : IA64TemplateEntry<0x0E, 1, 1, 3, 0, 0, 4>;  // .mmf
def : IA64TemplateEntry<0x0F, 1, 1, 3, 0, 1, 4>;  // .mmf;;
def : IA64TemplateEntry<0x10, 1, 2, 4, 0, 0, 5>;  // .mib
def : IA64TemplateEntry<0x11, 1, 2, 4, 0, 1, 5>;  // .mib;;
def : IA64TemplateEntry<0x12, 1, 4, 4, 0, 0, 7>;  // .mbb
def : IA64TemplateEntry<0x13, 1, 4, 4, 0, 1, 7>;  // .mbb;;
def : IA64TemplateEntry<0x16, 4, 4, 4, 0, 0, 8>;  // .bbb
def : IA64TemplateEntry<0x17, 4, 4, 4, 0, 1, 8>;  // .bbb;;
def : IA64TemplateEntry<0x18, 1, 1, 4, 0, 0, 5>;  // .mmb
def : IA64TemplateEntry<0x19, 1, 1, 4, 0, 1, 5>;  // .mmb;;
def : IA64TemplateEntry<0x1C, 1, 3, 4, 0, 0, 6>;  // .mfb
def : IA64TemplateEntry<0x1D, 1, 3, 4, 0, 1, 6>;  // .mfb;;

//===----------------------------------------------------------------------===//
// 4. Microarchitectural Dispersal Matrix (Itanium 1 .. Itanium 9500 Poulson)
//    ArchID matches IA64::MicroArchID in IA64BaseInfo.h.
//===----------------------------------------------------------------------===//

class IA64DispersalEntry<bits<3> archId, bits<4> maxBdl, bits<4> maxM,
                         bits<4> maxTrueM, bits<4> maxMLd, bits<4> maxMSt,
                         bits<4> maxI, bits<4> maxTrueI, bits<4> maxALU,
                         bits<4> maxF, bits<4> maxB, bit dynAToM,
                         bit prefMMInI, bit fourthBrOnly, bit avoidEvenMII> {
  bits<3> ArchID = archId;
  bits<4> MaxBundlesPerCycle = maxBdl;
  bits<4> MaxM = maxM;
  bits<4> MaxTrueM = maxTrueM;
  bits<4> MaxMLoad = maxMLd;
  bits<4> MaxMStore = maxMSt;
  bits<4> MaxI = maxI;
  bits<4> MaxTrueI = maxTrueI;
  bits<4> MaxALU = maxALU;
  bits<4> MaxF = maxF;
  bits<4> MaxB = maxB;
  bit DynamicAToM = dynAToM;
  bit PreferMMALUInI = prefMMInI;
  bit FourthBundleBranchOnly = fourthBrOnly;
  bit AvoidEvenMII = avoidEvenMII;
}

def IA64DispersalTable : GenericTable {
  let FilterClass = "IA64DispersalEntry";
  let CppTypeName = "DispersalTableEntry";
  let Fields = ["ArchID", "MaxBundlesPerCycle", "MaxM", "MaxTrueM",
                "MaxMLoad", "MaxMStore", "MaxI", "MaxTrueI", "MaxALU",
                "MaxF", "MaxB", "DynamicAToM", "PreferMMALUInI",
                "FourthBundleBranchOnly", "AvoidEvenMII"];
  let PrimaryKey = ["ArchID"];
  let PrimaryKeyName = "lookupDispersalLimits";
  let PrimaryKeyEarlyOut = true;
}

// 0: Itanium 1 (Merced) - 6-wide (2 bundles/cycle), 2M + 2I + 2F + 3B.
def : IA64DispersalEntry<0, 2, 2, 2, 2, 2, 2, 2, 4, 2, 3, 0, 0, 0, 0>;
// 1: Itanium 2 (McKinley/Madison) - 6-wide (2 bundles/cycle), 4M + 2I + 2F + 3B.
def : IA64DispersalEntry<1, 2, 4, 4, 2, 2, 2, 2, 6, 2, 3, 1, 0, 0, 0>;
// 2: Montecito / Montvale (Itanium 2 9000/9100) - 6-wide, 4M + 2I + 2F + 3B.
def : IA64DispersalEntry<2, 2, 4, 4, 2, 2, 2, 2, 6, 2, 3, 1, 0, 0, 0>;
// 3: Tukwila (Itanium 9300) - 6-wide, 4M + 2I + 2F + 3B.
def : IA64DispersalEntry<3, 2, 4, 4, 2, 2, 2, 2, 6, 2, 3, 1, 0, 0, 0>;
// 4: Poulson / Kittson (Itanium 9500) - 12-wide (4 bundles/cycle),
//    2M + 2I + 2A + 2F + 3B; 4th bundle B-only; avoid even-address .mi;i.
def : IA64DispersalEntry<4, 4, 4, 2, 2, 2, 4, 2, 6, 2, 3, 1, 1, 1, 1>;
