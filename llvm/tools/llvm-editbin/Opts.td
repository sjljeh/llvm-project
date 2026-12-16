include "llvm/Option/OptParser.td"

// editbin.exe accepts options starting with either '/' or '-'.

class F<string name> : Flag<["/", "-"], name>;
class P<string name, string help> :
      Joined<["/", "-"], name#":">, HelpText<help>;

multiclass B<string name, string help_on, string help_off> {
  def "" : F<name>, HelpText<help_on>;
  def _no : F<name#":NO">, HelpText<help_off>;
}

// General options
def nologo : F<"NOLOGO">, HelpText<"Suppress startup banner">;
def help : F<"HELP">, HelpText<"Display available options">;
def h : F<"H">, Alias<help>;
def help_q : Flag<["/??", "-??", "/?", "-?"], "">, Alias<help>;

// COFF FileHeader.Characteristics flags
defm largeaddressaware : B<"LARGEADDRESSAWARE",
    "Indicate image can handle addresses larger than 2 GB",
    "Indicate image cannot handle addresses larger than 2 GB">;
def swaprun : P<"SWAPRUN", "Set or clear swap-run flags (CD|NET|!CD|!NET)">,
    MetaVarName<"{[!]CD|[!]NET}">;

// OptionalHeader.DllCharacteristics flags
defm highentropyva : B<"HIGHENTROPYVA",
    "Enable 64-bit ASLR (IMAGE_DLL_CHARACTERISTICS_HIGH_ENTROPY_VA)",
    "Disable 64-bit ASLR">;
defm dynamicbase : B<"DYNAMICBASE",
    "Enable ASLR (IMAGE_DLL_CHARACTERISTICS_DYNAMIC_BASE)",
    "Disable ASLR">;
defm integritycheck : B<"INTEGRITYCHECK",
    "Require code integrity signature check",
    "Do not require code integrity signature check">;
defm nxcompat : B<"NXCOMPAT",
    "Enable Data Execution Prevention (DEP)",
    "Disable Data Execution Prevention (DEP)">;
defm allowisolation : B<"ALLOWISOLATION",
    "Allow manifest isolation (clear NO_ISOLATION)",
    "Disable manifest isolation (set NO_ISOLATION)">;
defm allowbind : B<"ALLOWBIND",
    "Allow DLL binding (clear NO_BIND)",
    "Disallow DLL binding (set NO_BIND)">;
defm appcontainer : B<"APPCONTAINER",
    "Mark image to run in an AppContainer",
    "Clear AppContainer flag">;
def guard : P<"GUARD",
    "Enable or disable Control Flow Guard / EHCont / Return Signing (CF|NO|EHCONT|EHCONT:NO|SIGNRETURN|SIGNRETURN:NO)">,
    MetaVarName<"{CF|NO|EHCONT[:NO]|SIGNRETURN[:NO]}">;
defm tsaware : B<"TSAWARE",
    "Mark image as Terminal Server aware",
    "Clear Terminal Server aware flag">;
defm cetcompat : B<"CETCOMPAT",
    "Mark image as compatible with CET Shadow Stack",
    "Clear CET Shadow Stack compatibility flag">;

// OptionalHeader numeric fields
def stack : P<"STACK", "Set stack reserve and optional commit size">,
    MetaVarName<"reserve[,commit]">;
def heap : P<"HEAP", "Set heap reserve and optional commit size">,
    MetaVarName<"reserve[,commit]">;
def subsystem : P<"SUBSYSTEM", "Set subsystem and optional version">,
    MetaVarName<"name[,major[.minor]]">;
def osversion : P<"OSVERSION", "Set required operating system version">,
    MetaVarName<"major[.minor]">;
def version : P<"VERSION", "Set image version">,
    MetaVarName<"major[.minor]">;
def release : F<"RELEASE">, HelpText<"Recompute PE checksum">;
def bind : F<"BIND">, HelpText<"Bind imports to DLL export addresses">;
def bind_colon : P<"BIND", "Bind imports using the specified DLL search path">,
    MetaVarName<"PATH=path">;
def errorreport : P<"ERRORREPORT",
    "Control internal error reporting (NONE|PROMPT|QUEUE|SEND)">,
    MetaVarName<"{NONE|PROMPT|QUEUE|SEND}">;
def ws : P<"WS", "Set working set flags (AGGRESSIVE)">,
    MetaVarName<"AGGRESSIVE">;
def rebase : F<"REBASE">, HelpText<"Rebase image to default base address">;
def rebase_colon : P<"REBASE", "Rebase image and apply base relocations">,
    MetaVarName<"[BASE=addr][,BASEFILE][,DOWN]">;

// Section header modifications
def section : P<"SECTION", "Modify section name and/or characteristics">,
    MetaVarName<"name[=newname],[!]{CDEIKOMPRSUW}[A{1248PTSX}]">;

// Load configuration modifications
def dependentloadflag : P<"DEPENDENTLOADFLAG",
    "Set LoadConfig DependentLoadFlags">,
    MetaVarName<"flag">;
