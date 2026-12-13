## Hello!  
This is my LLVM fork in which I aim to improve compatibility with Microsoft tools broadly.  

Work is happening here on the main branch. I update the patch set when I see fit with upstream LLVM, which often sees fixes trickle in for the same work that happens here. A typical rebase averages 3 merge conflicts per week of upstream work.  

### Work items done:  
* NEW PROGRAM llvm-armasm - the Microsoft-flavored 32-bit ARMv7 assembler  
* NEW PROGRAM llvm-armasm64 - the Microsoft-flavored AArch64 assembler  
* NEW PROGRAM llvm-ms-mc - a tool compatible with the Microsoft Message Compiler (mc.exe)  
* NEW PROGRAM llvm-midl - a tool compatible with Microsoft's IDL compiler (midl.exe)  
* llvm-mc gains the ability to understand IBM PowerPC assembly for Windows (pasm.exe)  
* llvm-ml64 is radically more compatible with Microsoft's ml64 (Microsoft AMD64 assembler)  
* llvm-ml is radically more compatible with Microsoft's ml (Microsoft IA32 assembler)  
* NEW ARCHITECTURE: Alpha  
* NEW PROGRAM llvm-asaxp - the Microsoft-flavored Alpha assembler  
* NEW ARCHITECTURE: Itanium  
* NEW PROGRAM llvm-ias - the Microsoft-flavored Itanium assembler  
* Windows for MIPS support, fully featured SEH and legacy MSVC CLI arguments and intrinsics  
* Windows for Alpha support, fully featured SEH and legacy MSVC CLI arguments and intrinsics  
* Windows for PowerPC support, fully featured SEH and legacy MSVC CLI arguments and intrinsics  
* Windows for Itanium support, legacy MSVC CLI arguments and intrinsics  
* Linux for Alpha support  
* OpenBSD for Alpha support  
* Linux for Itanium support  
* Alpha 32-bit address truncation support (-mtaso, -taso, -xtaso)  
* Microsoft's C++ [FH4](https://devblogs.microsoft.com/cppblog/making-cpp-exception-handling-smaller-x64/) support, for x64  
* Improvements in llvm-mt for Windows Manifests  
* Dozens of compatibility fixes in lld-link, tested against Microsoft's link.exe  
* Radically improved Windows driver support, for multiple architectures
* Radically improved compatibility in llvm-rc, tested against Microsoft's Resource Compiler (rc.exe).  
* Misc MSVC C/C++ compatibility improvements (pointer-parameter redeclarations, `#pragma function` for target builtins, `__declspec(intrin_type)` vector intrinsics).  
* Misc improvements with MSVC-like token parsing.  
* Radically improved compatibility with Windows C SEH for ARM32, ARM64, IA32 and AMD64.  
* An implementation of hypothetical RISC-V 64-bit Windows support, including C SEH. Default target is RVA22.  
* PPC/AXP/MIPS: When the target MSVC version is 7.0 or above, FH3-like C++ unwinding is emitted instead of the respective legacy formats.  
* Improved CodeView/PDB support  
* Improved compatibility with ARM64EC/ARM64X PE32+ handling

### What is tested:
* Removing all references to Clang in ReactOS and fully pretending to be MSVC and successfully assembling, compiling, linking and running AMD64/IA32 ReactOS and its automated tests, with the full suite of tools (llvm-ms-mc, llvm-rc, llvm-ml/ml64, lld-link, clang-cl, ...)  
* Compiling and running userspace Windows SDK sample programs from the Alpha and MIPS SDKs and running them on emulated machines  
* Tons of testing with exceptions, both C++ exceptions and C SEH, on multiple architectures

### What is NOT tested:  
* Most things. Expect bugs
* Itanium

### Items to be worked on in the future  
* Implementation for Microsoft's signtool.exe (dub. llvm-signtool)  
* Implementation for Apple codesign (dub. llvm-codesign)  
* Improve compatibility with Apple's lipo in llvm-lipo  
* Improve Windows MIPS support, i.e. assembler, further validate linker support.  
* PA-RISC?
* Anything else that comes to mind.  

### Prebuilt binaries?
Windows only, please see the [releases page](https://github.com/sjljeh/llvm-project/releases/).  

### AI Disclaimer.
These improvements are highly assisted by LLM. However I have done my best in ensuring excellent input and testing where possible. My goal here is to leave everyone with a much better fork to work with than nothing at all. Feel free to file bugs or feature requests.  

### Special notes.
* There has been notable interest from others for putting significant effort in Itanium optimization. I will be working on this on a perpetual basis, albeit likely inconsistent.  
* I'm not really interested in upstreaming to LLVM as I can't stand by everything line for line myself. Although a good 25% of commits these days upstream seem assisted by Claude Code, let alone other LLM vendors - who knows, maybe I have a chance? In any case, if you are interested in upstreaming, please open an issue to notify me of what you're interested in contributing to upstream and set me as the author.  
* In need of machines, remote access or otherwise. Especially Itanium boxes. Any Alpha machines able to be provided, and maybe even PA-RISC.  
* Otherwise open to funding more of this fork, guided by my (limited) expertise, please reach out!  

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
