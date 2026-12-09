include "llvm/Option/OptParser.td"

// All the switches can be preceded by either '/' or '-'.

def DEFINE : Joined<["/", "-"], "DEFINE:">, HelpText<"Define a symbol in the output object">, MetaVarName<"symbol">;
def FOLDDUPS : Flag<["/", "-"], "FOLDDUPS">, HelpText<"Fold duplicate resources">;
def MACHINE : Joined<["/", "-"], "MACHINE:">, HelpText<"Machine architecture">, MetaVarName<"{ALPHA|ALPHA64|ARM|ARM64|ARM64EC|ARM64X|MIPS|PPC|RISCV32|RISCV64|X64|X86}">;
def NOLOGO : Flag<["/", "-"], "NOLOGO">, HelpText<"Suppress copyright banner">;
def OUT : Joined<["/", "-"], "OUT:">, HelpText<"Output file">, MetaVarName<"filename">;
def READONLY : Flag<["/", "-"], "READONLY">, HelpText<"Make resource section read-only">;
def VERBOSE : Flag<["/", "-"], "VERBOSE">, HelpText<"Use verbose output">;
def HELP : Flag<["/", "-"], "HELP">, HelpText<"Display available options">;
def H : Flag<["/", "-"], "H">, Alias<HELP>;
def HELP_Q : Flag<["/?", "-?"], "">, Alias<HELP>;

// Extensions.

def TIMESTAMP : Joined<["/", "-"], "TIMESTAMP:">,
    HelpText<"Timestamp for coff header, defaults to current time">;
