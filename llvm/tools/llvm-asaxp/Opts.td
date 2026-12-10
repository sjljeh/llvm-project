include "llvm/Option/OptParser.td"

class AsAxpFlag<string name> : Flag<["-", "/"], name>;
class AsAxpJoined<string name> : Joined<["-", "/"], name>;
class AsAxpJoinedOrSeparate<string name> :
    JoinedOrSeparate<["-", "/"], name>;

// Digital/Microsoft ASAXP 2.1 command-line interface.
def help : AsAxpFlag<"help">, HelpText<"Display available options">;
def help_question : AsAxpFlag<"?">, Alias<help>;
def nologo : AsAxpFlag<"nologo">, HelpText<"Suppress the sign-on banner">;
def nopp : AsAxpFlag<"nopp">, HelpText<"Do not preprocess the input">;
def define : AsAxpJoinedOrSeparate<"D">, MetaVarName<"<symbol>[=<value>]">,
             HelpText<"Define a preprocessor symbol">;
def undefine : AsAxpJoinedOrSeparate<"U">, MetaVarName<"<symbol>">,
               HelpText<"Undefine a preprocessor symbol">;
def include_path : AsAxpJoinedOrSeparate<"I">, MetaVarName<"<dir>">,
                   HelpText<"Add an include search path">;
def output : AsAxpJoinedOrSeparate<"Fo">, MetaVarName<"<file>">,
             HelpText<"Write object output to <file>">;
def output_short : AsAxpJoinedOrSeparate<"o">, Alias<output>;
def debug_lines : AsAxpFlag<"Zd">,
                  HelpText<"Emit line and public-symbol debug information">;
def debug_info : AsAxpFlag<"Zi">,
                 HelpText<"Emit symbolic debug information">;
def debug_g : AsAxpFlag<"g">, Alias<debug_info>;
def warnings_as_errors : AsAxpFlag<"WX">,
                         HelpText<"Treat assembler warnings as errors">;
def warnings_as_errors_off : AsAxpFlag<"WX-">;
def warn_level : AsAxpJoined<"W">, MetaVarName<"<level>">,
                 HelpText<"Set warning level">;
def optimize_off : AsAxpFlag<"O0">,
                   HelpText<"Disable assembly scheduling">;
def optimize_on : AsAxpFlag<"O1">,
                  HelpText<"Enable assembly scheduling (default)">;
def resumption_safe : AsAxpFlag<"resumption_safe">;
def symbols_aligned : AsAxpFlag<"symbols_aligned_0mod4">;
def symbols_unaligned : AsAxpFlag<"symbols_not_aligned">;
def stack_aligned : AsAxpFlag<"stack_aligned_0mod8">;
def stack_unaligned : AsAxpFlag<"stack_not_aligned">;
def eflag : AsAxpJoinedOrSeparate<"eflag">, MetaVarName<"<flags>">;
def qapdst : AsAxpFlag<"QApdst">;
def qapdsg : AsAxpFlag<"QApdsg">;
def qapdsa : AsAxpFlag<"QApdsa">;
def qapdie : AsAxpFlag<"QApdie">;
def qapdca : AsAxpFlag<"QApdca">;

// Architecture mode switches (Alpha32 TASO vs. Alpha64).
def machine : AsAxpJoined<"machine:">, MetaVarName<"<alpha|alpha64>">,
              HelpText<"Select Alpha TASO or Alpha64 COFF output">;
def taso : AsAxpFlag<"taso">, Alias<machine>, AliasArgs<["alpha"]>;
def a32 : AsAxpFlag<"a32">, Alias<machine>, AliasArgs<["alpha"]>;
def mode_32 : AsAxpFlag<"32">, Alias<machine>, AliasArgs<["alpha"]>;
def m32 : AsAxpFlag<"m32">, Alias<machine>, AliasArgs<["alpha"]>;
def ap32 : AsAxpFlag<"Ap32">, Alias<machine>, AliasArgs<["alpha"]>;
def a64 : AsAxpFlag<"a64">, Alias<machine>, AliasArgs<["alpha64"]>;
def mode_64 : AsAxpFlag<"64">, Alias<machine>, AliasArgs<["alpha64"]>;
def m64 : AsAxpFlag<"m64">, Alias<machine>, AliasArgs<["alpha64"]>;
def ap64 : AsAxpFlag<"Ap64">, Alias<machine>, AliasArgs<["alpha64"]>;
def target : Separate<["-", "--", "/"], "target">, MetaVarName<"<triple>">,
             HelpText<"Set target triple (e.g. alpha-pc-windows-msvc or alpha64-pc-windows-msvc)">;
def target_eq : Joined<["-", "--"], "target=">, Alias<target>;

// Alpha CPU selection switches.
def mcpu : Joined<["-", "--", "/"], "mcpu=">, MetaVarName<"<cpu>">,
           HelpText<"Select target Alpha CPU model (ev4..ev8, 21064..21464)">;
def cpu_21064 : AsAxpFlag<"21064">, Alias<mcpu>, AliasArgs<["ev4"]>;
def cpu_21064a : AsAxpFlag<"21064a">, Alias<mcpu>, AliasArgs<["ev4"]>;
def cpu_21066 : AsAxpFlag<"21066">, Alias<mcpu>, AliasArgs<["ev4"]>;
def cpu_21164 : AsAxpFlag<"21164">, Alias<mcpu>, AliasArgs<["ev5"]>;
def cpu_21164a : AsAxpFlag<"21164a">, Alias<mcpu>, AliasArgs<["ev56"]>;
def cpu_21164pc : AsAxpFlag<"21164pc">, Alias<mcpu>, AliasArgs<["pca56"]>;
def cpu_21264 : AsAxpFlag<"21264">, Alias<mcpu>, AliasArgs<["ev6"]>;
def cpu_21264a : AsAxpFlag<"21264a">, Alias<mcpu>, AliasArgs<["ev67"]>;
def cpu_21364 : AsAxpFlag<"21364">, Alias<mcpu>, AliasArgs<["ev7"]>;
def cpu_21464 : AsAxpFlag<"21464">, Alias<mcpu>, AliasArgs<["ev7"]>;
def cpu_ev4 : AsAxpFlag<"ev4">, Alias<mcpu>, AliasArgs<["ev4"]>;
def cpu_ev5 : AsAxpFlag<"ev5">, Alias<mcpu>, AliasArgs<["ev5"]>;
def cpu_ev56 : AsAxpFlag<"ev56">, Alias<mcpu>, AliasArgs<["ev56"]>;
def cpu_pca56 : AsAxpFlag<"pca56">, Alias<mcpu>, AliasArgs<["pca56"]>;
def cpu_ev6 : AsAxpFlag<"ev6">, Alias<mcpu>, AliasArgs<["ev6"]>;
def cpu_ev67 : AsAxpFlag<"ev67">, Alias<mcpu>, AliasArgs<["ev67"]>;
def cpu_ev68 : AsAxpFlag<"ev68">, Alias<mcpu>, AliasArgs<["ev67"]>;
def cpu_ev7 : AsAxpFlag<"ev7">, Alias<mcpu>, AliasArgs<["ev7"]>;
def cpu_ev8 : AsAxpFlag<"ev8">, Alias<mcpu>, AliasArgs<["ev7"]>;
def qa21064 : AsAxpFlag<"QA21064">, Alias<mcpu>, AliasArgs<["ev4"]>;
def qa21164 : AsAxpFlag<"QA21164">, Alias<mcpu>, AliasArgs<["ev5"]>;
def qa21164a : AsAxpFlag<"QA21164A">, Alias<mcpu>, AliasArgs<["ev56"]>;
def qa21264 : AsAxpFlag<"QA21264">, Alias<mcpu>, AliasArgs<["ev6"]>;
def qa21264a : AsAxpFlag<"QA21264A">, Alias<mcpu>, AliasArgs<["ev67"]>;
def qa21364 : AsAxpFlag<"QA21364">, Alias<mcpu>, AliasArgs<["ev7"]>;
