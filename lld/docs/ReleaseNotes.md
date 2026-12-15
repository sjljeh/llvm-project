<!-- If you want to modify sections/contents permanently, you should modify both
ReleaseNotes.md and ReleaseNotesTemplate.txt. -->

(lld-release-release-notes)=

# lld {{ release | default("") }} Release Notes

```{contents}
:local: true
```

::::{only} PreRelease

:::{warning}
These are in-progress notes for the upcoming LLVM {{ release | default("") }} release.
Release notes for previous releases can be found on
[the Download Page](https://releases.llvm.org/download.html).
:::
::::

## Introduction

This document contains the release notes for the lld linker, release {{ release | default("") }}.
Here we describe the status of lld, including major improvements
from the previous release. All lld releases may be downloaded
from the [LLVM releases web site](https://llvm.org/releases/).

## Non-comprehensive list of changes in this release

### ELF Improvements

* Added `--pass-plugin-arg=<plugin>,<arg>`, which passes `<arg>` to the pass plugin named `<plugin>`.
* `--mmap-output-file` and `--no-mmap-output-file` were swapped in LLVM 21 and 22.
  They now mean what they say again; the default behavior is unchanged.

### Breaking changes

* On x86-64, large sections are now placed after `.bss` in the order `.ltext`, `.lrodata`, `.ldata`, `.lbss`, so that they do not sit between small sections or between small sections and the ELF header.
  `-z lrodata-after-bss` is the default and selects this order: compared with its previous behavior, `.ltext` moves after `.bss` and `.lbss` moves after `.ldata`.
  `-z nolrodata-after-bss` restores the previous default layout.

### COFF Improvements

* Non-standard section names prefixed with `.llvm.` or `llvm_` are no longer
  truncated to the 8-character COFF limit. These sections hold LLVM-specific
  metadata (such as GPU bitcode and offloading information) that are read from
  disk by LLVM tools and libraries using the COFF reader, not from the runtime
  image. Preserving their full names in the string table allows these tools to 
  reliably locate and access them.
* `lld-link` now emits the PDB FIXUP stream when linking with
  `/debug /debugtype:cv,fixup` or `/debug /profile`. The stream is present even
  when there are no fixup records, and can be inspected with
  `llvm-pdbutil dump --fixups`.
  The stream includes linker-generated import, delay-import, and export
  tables on both 32-bit and 64-bit targets, 64-bit delay-load thunks and
  dispatchers, and x64 delay-dispatcher unwind table references.
* `lld-link` now discards replaced `IMAGE_COMDAT_SELECT_LARGEST` sections and
  matches `link.exe` COMDAT duplicate/selection diagnostics (including
  `LNK1179` for duplicate COMDATs within the same object file).
* `lld-link` now rejects leaderless COMDAT sections with an error matching
  `link.exe` `LNK1143`.
* `lld-link` now emits `[Pdata]` and `[Xdata]` PDB DBI debug streams when
  `/debugtype:pdata` is active (including by default under `/driver`,
  `/driver:wdm`, and `/driver:uponly`).
* `/Brepro` now emits a 36-byte SHA-256 `IMAGE_DEBUG_TYPE_REPRO` debug
  directory payload matching `link.exe`.
* Added support for `/mapinfo:pdata` (including comma-separated `/mapinfo:`
  arguments) and aligned `/mapinfo:exports` ordinal sorting and `NONAME`
  formatting with `link.exe`.
* Added support for `/sourcelink:<file>` to embed Source Link JSON files as
  named streams in the output PDB.
* Added support for `/pdbinject:mapfile` to embed a zstd-compressed map file
  in the PDB `/CompressedMapFile` stream using the MSVC `SLPM` format.
* Implemented `/pdbstripped[:<file>]` to generate stripped public PDB files
  sharing the full PDB's GUID and Age.
* Added support for `/wx:<codes>` and `/ignore:<codes>` to control warning-as-error
  and suppression behavior for numbered `LNK` warnings.
* Added support for `/warnunusedlibs` (`LNK4324`) and `/verbose:unusedlibs`.
* Added support for `/verbose:icf` and `/verbose:ref`.
* Accepted additional MSVC `link.exe` compatibility flags as no-ops.
* Added support for `/base:@<file>,<key>` base address files with `LNK4198`
  fallback when `<key>` is missing.
* `/pdbaltpath` now expands general `%VAR%` environment variables in addition
  to `%_PDB%` and `%_EXT%`.
* `/wholearchive:<name>` now matches archives by basename (including
  `.drectve` `/defaultlib` inputs) and eagerly includes `-start-lib` inputs.
* Improved `/section` attribute handling to support attribute negation (`!`),
  `K`/`P` semantics, multi-flag accumulation, `ALIGN=#`, and discardable
  section ordering.
* Default OS and subsystem version is now 6.02 for ARM, ARM64, and
  `/appcontainer` images, and `/appcontainer` with `/dynamicbase:no` is now
  rejected.
* Aligned PE header and section defaults with `link.exe` for `/driver`,
  `/driver:wdm`, EFI, BootApp, and POSIX subsystems.
* `/dynamicbase:no` now implies `/fixed` for regular executables (matching
  `link.exe`).
* Matched `link.exe` defaults and validation for `/largeaddressaware`,
  `/highentropyva`, default `ImageBase`, and AMD64 `IMAGE_REL_AMD64_ADDR32`
  relocations.
* Under `/kernel`, `lld-link` now warns (`LNK4257`) on object files not
  compiled with `/kernel`.
* `lld-link` now warns (`LNK4078`) when multiple output sections share a name
  with different attributes.
* PE optional header `BaseOfCode`, `SizeOfCode`, `BaseOfData`, and
  `SizeOfUninitializedData` are now computed across all matching sections.
* Added support for `.def` `SECTIONS` directives, `/def` export precedence over
  `/export`, and `LNK4017`/`LNK4197` warnings.
* `.edata` now records the `.def` `LIBRARY` name and warns when it differs
  from `/out`.
* `lld-link` now defers `__delayLoadHelper2` rooting until delay-loaded
  imports exist and warns (`LNK4199`) on unused `/delayload` entries.
* Added support for `/delay:unload` and `/delay:nobind` (including PDB fixup
  entries for bound and unload delay-load tables).
* `/guard:ehcont` now diagnoses unsupported x86 and ARMNT targets (`LNK1246`)
  and objects with live EH handlers not compiled with `/guard:ehcont`
  (`LNK2047`).
* Under `/guard:cf`, `lld-link` now places the delay-load IAT in a dedicated
  `.didat` section and sets `PROTECT_DELAYLOAD_IAT` and
  `DELAYLOAD_IAT_IN_ITS_OWN_SECTION` in `GuardFlags` (including on ARM64X).
* Added support for `/exportpadmin[:<N>]` and enabled unconditional
  `/functionpadmin` padding on x64, ARMNT, and ARM64 matching `link.exe`.
* Added support for `/emitvolatilemetadata`, `__volatile_metadata`, and
  `.voltbl`/`@vol.md` volatile metadata aggregation in LoadConfig.
* Added fallback symbol resolution for MSVC function override `_*_$fo$`
  symbols to `_*_$fo_default$`.

### MinGW Improvements

### MachO Improvements

* Added `--icf=relaxed_thunks` on arm64, which allows direct calls to bypass
  thunks and branch directly to the function body. This mode may affect debugger
  and tooling assumptions about function entry addresses.
* `-objc_category_merging` now implies `--check-category-conflicts`, reporting
  conflicting Objective-C category and class methods.
* Added `--pass-plugin-arg=<plugin>,<arg>`, as in ELF.
* `__objc_stubs` entries are now ordered by the priority of the sections that
  call them, so that stubs reached from prioritized code are laid out together.
  This applies whenever section priorities exist, such as with `-order_file`.
* Added support for Objective-C class-message stubs
  (`_objc_msgSendClass$<selector>$_OBJC_CLASS_$_<class>`), which load the
  class object, selector, and `objc_msgSend` target. Supported on arm64; other
  architectures report an error.

* Added `--warn-missing-subsections-via-symbols` and
  `--no-warn-missing-subsections-via-symbols` to lld to warn when input object
  files lack the `MH_SUBSECTIONS_VIA_SYMBOLS` flag, which prevents
  dead-stripping and subsection splitting.

### WebAssembly Improvements

* Added support for resolving and merging common data symbols (allocating them
  into .bss.common in executable/shared module links, or merging them with max
  size/alignment in relocatable -r links). See
  https://github.com/WebAssembly/tool-conventions/pull/267

#### Fixes
