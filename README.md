### Alpha architecture reintroduced
* Windows Alpha support for 32-bit NT4 and 64-bit Alpha
* Linux, NetBSD and OpenBSD are implemented, but untested
* Full architecture modeling including errata, from 21064 to 21464 (optimizer)
* New tool `llvm-asaxp`, a reimplementation of the Windows DEC Alpha assembler `AsAxp.exe`
* Includes full C SEH support and C++ unwinding
* Compiler flags in clang-cl reimplemented that were Alpha related (/Qa...)

### Itanium architecture reintroduced
* Windows Itanium support for Windows XP / Windows Server 2003 thru 2008
* Linux support is implemented, but untested
* Full architecture modeling including errata, from Merced to Kittson (optimizer)
* New tool `llvm-ias`, a reimplementation of the Windows Itanium assembler `ias.exe`
* Note: A0 to C stepping errata is not implemented

### Windows for MIPS
* Windows NT 4 MIPS support
* Misc. fixes to MIPS in general
* Includes full C SEH support and C++ unwinding
* Compiler flags in clang-cl reimplemented that were MIPS related (e.g. /Qm...)

### Windows for PowerPC
* Windows NT 4 PowerPC support
* Misc. fixes to legacy PowerPC in general
* Includes full C SEH support and C++ unwinding
* Compiler flags in clang-cl reimplemented that were PPC related (e.g. /Qp...)
* PASM assembler support improved

### Hypothetical RISC-V 64-bit Windows
* RVA22 minimum target
* `x4 == PTEB/KPCR`, `x3` is reserved, FH4 by default, Microsoft LLP64
* If interested on a more technical basis, please read the commits!

### Improved Windows compatibility across the board
* Perfect C SEH support, including `/EHa` asynchronous exceptions
* Compatibility for legacy C runtimes for multiple architectures (NT 4+)
* Full C++ FH4 support and optimizations
* `llvm-ml` and `llvm-ml64` are now fully compatible with MASM
* Driver support (`/DRIVER`, `/DRIVER:WDM`, EFI)
* `/APPCONTAINER`
* `/PDBSTRIPPED` public PDB generation
* ARM64X, ARM64EC support, including thunk generation
* `/ALTERNATENAME`
* `/SAFESEH`, `/GUARD:CF`, 
* ARM32 has first-class support, dozens of bugfixes everywhere
* X86-32 un-bitrotted, bugs fixed
* Countless additions to support MSVC C++ behavior, flags, and other proprietary mechanics
* Match name mangling everywhere
* Match ABI everywhere
* LTO on Windows improvements
* Hotpatching support
* CodeView support massively improved
* llvm-mt tool made to be actually compatible with Windows Manifests
* New llvm-armasm and llvm-armasm64 tools, compatible with the Microsoft ARM and ARM64 assemblers `armasm.exe` and `armasm64.exe`
* New `llvm-ms-mc` tool, compatible with Windows SDK `mc.exe` (Microsoft Message Compiler)
* New `llvm-mdmerge` tool, compatible with `mdmerge.exe`
* New `llvm-midl` tool, compatible with `midl.exe` (Microsoft IDL compiler supporting COM/RPC, WinRT WinMD, ...)
* New `llvm-mofcomp` tool, compatible with `mofcomp.exe` (WMI MOF compiler)
* New `llvm-winmdidl` tool, compatible with `winmdidl.exe` (WinMD-to-MIDL decompiler)
* New `llvm-editbin` tool, compatible with `editbin.exe` (PE32/PE32+ header, flag, section, rebase, bind, CET, and checksum editor tool)
* Match MSVC in x86-32, x64, ARM32 and ARM64 intrinsics and builtins, e.g. `__lidt` et al.
* Extended `#pragma section` and KMDF support
* TLS bugfixes, everywhere
* And much much more...

# The LLVM Compiler Infrastructure

[![OpenSSF Scorecard](https://api.securityscorecards.dev/projects/github.com/llvm/llvm-project/badge)](https://securityscorecards.dev/viewer/?uri=github.com/llvm/llvm-project)
[![OpenSSF Best Practices](https://www.bestpractices.dev/projects/8273/badge)](https://www.bestpractices.dev/projects/8273)
[![libc++](https://github.com/llvm/llvm-project/actions/workflows/libcxx-pr-conformance-tests.yaml/badge.svg?branch=main&event=schedule)](https://github.com/llvm/llvm-project/actions/workflows/libcxx-pr-conformance-tests.yaml?query=event%3Aschedule)

Welcome to the LLVM project!

This repository contains the source code for LLVM, a toolkit for the
construction of highly optimized compilers, optimizers, and run-time
environments.

The LLVM project has multiple components. The core of the project is
itself called "LLVM". This contains all of the tools, libraries, and header
files needed to process intermediate representations and convert them into
object files. Tools include an assembler, disassembler, bitcode analyzer, and
bitcode optimizer.

C-like languages use the [Clang](https://clang.llvm.org/) frontend. This
component compiles C, C++, Objective-C, and Objective-C++ code into LLVM bitcode
-- and from there into object files, using LLVM.

Other components include:
the [libc++ C++ standard library](https://libcxx.llvm.org),
the [LLD linker](https://lld.llvm.org), and more.

## Getting the Source Code and Building LLVM

Consult the
[Getting Started with LLVM](https://llvm.org/docs/GettingStarted.html#getting-the-source-code-and-building-llvm)
page for information on building and running LLVM.

For information on how to contribute to the LLVM project, please take a look at
the [Contributing to LLVM](https://llvm.org/docs/Contributing.html) guide.

## Getting in touch

Join the [LLVM Discourse forums](https://discourse.llvm.org/), [Discord
chat](https://discord.gg/xS7Z362),
[LLVM Office Hours](https://llvm.org/docs/GettingInvolved.html#office-hours) or
[Regular sync-ups](https://llvm.org/docs/GettingInvolved.html#online-sync-ups).

The LLVM project has adopted a [code of conduct](https://llvm.org/docs/CodeOfConduct.html) for
participants to all modes of communication within the project.
