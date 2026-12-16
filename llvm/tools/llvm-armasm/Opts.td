include "llvm/Option/OptParser.td"

def arm32_only : OptionFlag;
def arm64_only : OptionFlag;

class LLVMFlag<string name> : Flag<["--", "-"], name>;
class LLVMJoined<string name> : Joined<["--", "-"], name>;

class ArmAsmFlag<string name> : Flag<["-", "/"], name>;
class ArmAsmJoined<string name> : Joined<["-", "/"], name>;
class ArmAsmSeparate<string name> : Separate<["-", "/"], name>;
class ArmAsmJoinedOrSeparate<string name> : JoinedOrSeparate<["-", "/"], name>;

def filetype : LLVMJoined<"filetype=">, Values<"obj,asm,null">,
               HelpText<"Emit a file with the given type (obj, asm, null)">;
def fatal_warnings : LLVMFlag<"fatal-warnings">,
                     HelpText<"Treat warnings as errors">;

def help : ArmAsmFlag<"h">, HelpText<"Display available options">;
def help_long : ArmAsmFlag<"help">, Alias<help>;
def help_q : ArmAsmFlag<"?">, Alias<help>;
def help_dashdash : LLVMFlag<"help">, Alias<help>;

def output_file : ArmAsmJoinedOrSeparate<"o">, MetaVarName<"<file>">,
                  HelpText<"Specify the output object file">;
def output_fo : ArmAsmJoinedOrSeparate<"Fo">, Alias<output_file>;

def include_path : ArmAsmJoinedOrSeparate<"I">, MetaVarName<"<dir>">,
                   HelpText<"Add directory (or semicolon-separated list) to include search path">;

def predefine : ArmAsmSeparate<"predefine">, MetaVarName<"<directive>">,
                HelpText<"Pre-execute a SETA, SETL, or SETS directive">;
def predefine_pd : ArmAsmSeparate<"pd">, Alias<predefine>;

def via : ArmAsmSeparate<"via">, MetaVarName<"<file>">,
          HelpText<"Read additional command-line arguments from <file>">;

def errors_file : ArmAsmSeparate<"errors">, MetaVarName<"<file>">,
                  HelpText<"Redirect error and warning diagnostics to <file>">;
def errors_e : ArmAsmSeparate<"e">, Alias<errors_file>;

def debug_info : ArmAsmFlag<"g">, HelpText<"Generate CodeView debug information">;
def debug_hash : ArmAsmJoined<"gh:">, MetaVarName<"<SHA1|SHA_256>">,
                 HelpText<"Checksum algorithm for debug info (SHA1 or SHA_256)">;

def machine : ArmAsmSeparate<"machine">, MetaVarName<"<machine>">,
              HelpText<"Target machine (ARM, THUMB, ARMCE, ARM64, ARM64EC)">;

def oldit : ArmAsmFlag<"oldit">, Flags<[arm32_only]>,
            HelpText<"Allow legacy multi-instruction Thumb-2 IT blocks">;
def thumb16 : ArmAsmFlag<"16">, Flags<[arm32_only]>,
              HelpText<"Assemble Thumb instructions (default on 32-bit ARM)">;
def arm32 : ArmAsmFlag<"32">, Flags<[arm32_only]>,
            HelpText<"Assemble 32-bit ARM instructions">;
def coff_thumb2_only : ArmAsmFlag<"coff_thumb2_only">, Flags<[arm32_only]>,
                       HelpText<"Restrict assembly to Thumb-2 COFF instructions">;

def nologo : ArmAsmFlag<"nologo">, HelpText<"Suppress startup banner">;
def noesc : ArmAsmFlag<"noesc">,
            HelpText<"Disable C-style backslash escape sequences in strings">;
def noesc_short : ArmAsmFlag<"noe">, Alias<noesc>;

def nowarn : ArmAsmFlag<"nowarn">, HelpText<"Suppress all warnings">;
def nowarn_short : ArmAsmFlag<"now">, Alias<nowarn>;

def ignore_warn : ArmAsmSeparate<"ignore">, MetaVarName<"<num[,...]>">,
                  HelpText<"Suppress specific A4xxx warning number(s)">;

def warnings_as_errors : ArmAsmFlag<"WX">, Alias<fatal_warnings>,
                         HelpText<"Treat warnings as errors">;

def guard_ehcont : ArmAsmFlag<"guard:ehcont">,
                   HelpText<"Enable EH continuation metadata in @feat.00">;
def guard_ehcont_off : ArmAsmFlag<"guard:ehcont-">,
                       HelpText<"Disable EH continuation metadata in @feat.00">;

def sourcelink : ArmAsmJoined<"sourcelink:">, MetaVarName<"<file>">,
                 HelpText<"Embed SourceLink JSON file in debug info">;

def func_override : ArmAsmJoined<"funcOverride:">, MetaVarName<"<func>">,
                    Flags<[arm64_only]>,
                    HelpText<"Emit ARM64 function override metadata for <func>">;

def error_report : ArmAsmJoined<"errorReport:">, Flags<[HelpHidden]>,
                   HelpText<"Deprecated error reporting option (ignored)">;
