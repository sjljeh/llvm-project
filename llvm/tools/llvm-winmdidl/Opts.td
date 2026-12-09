include "llvm/Option/OptParser.td"

class F<string name, string help> :
    Flag<["/", "-"], name>, HelpText<help>;
class S<string name, string help> :
    Separate<["/", "-"], name>, HelpText<help>;
class J<string name, string help> :
    Joined<["/", "-"], name>, HelpText<help>;

// Help
def help : F<"?", "Display available options">;
def help_h : F<"h", "Display available options">, Alias<help>;
def help_long : F<"help", "Display available options">, Alias<help>;
def help_dash : Flag<["--"], "help">, Alias<help>;

// Banner / logging / timing
def nologo : F<"nologo", "Suppress startup banner">;
def banner : F<"banner", "Display startup banner">;
def banner_colon : J<"banner:", "Prepend custom banner text from file to generated .idl files">;
def time_opt : F<"time", "Display total execution time">;

// Output & encoding
def outdir : S<"outdir", "Specify destination directory for generated .idl files">;
def outdir_colon : J<"outdir:", "Specify destination directory for generated .idl files">;
def utf8 : F<"utf8", "Emit generated .idl files as UTF-8 with BOM">;

// Metadata resolution & filtering
def metadata_dir : S<"metadata_dir", "Specify directory containing reference .winmd metadata">;
def metadata_dir_colon : J<"metadata_dir:", "Specify directory containing reference .winmd metadata">;
def include_dir : S<"I", "Specify include directory">;
def include_dir_colon : J<"I:", "Specify include directory">;
def nosystemdeclares : F<"nosystemdeclares", "Suppress generic declare blocks for system Windows types">;
def reserved_types : S<"reservedTypes", "Specify file listing reserved type names">;
def reserved_types_colon : J<"reservedTypes:", "Specify file listing reserved type names">;
def empty_namespace_file : S<"emptyNamespaceFile", "Specify file listing empty namespaces to emit">;
def empty_namespace_file_colon : J<"emptyNamespaceFile:", "Specify file listing empty namespaces to emit">;

// Version check & compatibility
def supressversioncheck : F<"supressversioncheck", "Suppress WinMD metadata version checks">;
def suppressversioncheck : F<"suppressversioncheck", "Suppress WinMD metadata version checks">;
def version : S<"version", "Specify generator version string">;
def version_colon : J<"version:", "Specify generator version string">;
