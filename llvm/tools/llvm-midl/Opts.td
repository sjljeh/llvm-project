include "llvm/Option/OptParser.td"

class F<string name, string help> :
    Flag<["/", "-"], name>, HelpText<help>;
class S<string name, string help> :
    Separate<["/", "-"], name>, HelpText<help>;
class JS<string name, string help> :
    JoinedOrSeparate<["/", "-"], name>, HelpText<help>;

// Help & diagnostics
def help : F<"?", "Display available options">;
def help_long : F<"help", "Display available options">, Alias<help>;
def help_dash : Flag<["--"], "help">, Alias<help>;
def nologo : F<"nologo", "Suppress startup banner">;
def nologo_upper : F<"NOLOGO", "Suppress startup banner">, Alias<nologo>;
def no_stamp : F<"no_stamp", "Do not emit compiler version or timestamp comments">;
def no_settings_comment : F<"no_settings_comment", "Suppress compiler settings comment in generated files">;
def sal : F<"sal", "Emit SAL annotations in generated header files">;
def no_sal : F<"no_sal", "Do not emit SAL annotations in generated header files">;
def sal_local : F<"sal_local", "Emit SAL annotations on [local] methods">;
def warn_error : F<"WX", "Treat warnings as errors">;
def no_warn : F<"no_warn", "Suppress compiler warnings">;
def warn_level : JS<"W", "Set warning level (0-4)">;
def diag_out : S<"o", "Redirect diagnostic output to file">;

// Output file controls
def out_dir : S<"out", "Specify destination directory for generated files">;
def header : S<"h", "Specify header file name">;
def header_long : S<"header", "Specify header file name">, Alias<header>;
def iid : S<"iid", "Specify IID definition file name">;
def proxy : S<"proxy", "Specify COM proxy/stub file name">;
def dlldata : S<"dlldata", "Specify dlldata.c file name">;
def tlb : S<"tlb", "Specify Type Library (.tlb) file name">;
def cstub : S<"cstub", "Specify RPC client stub file name">;
def sstub : S<"sstub", "Specify RPC server stub file name">;
def cstruct_out : S<"cstruct_out", "Specify C structure header file name">;
def notlb : F<"notlb", "Do not generate a Type Library">;
def oldtlb : F<"oldtlb", "Generate old format Type Library (compatibility)">;
def newtlb : F<"newtlb", "Generate MSFT v2 Type Library (default)">;
def define_guids : F<"define_guids", "Emit GUID definitions directly in the header">;
def client : S<"client", "Specify RPC client stub mode (stub|none)">;
def server : S<"server", "Specify RPC server stub mode (stub|none)">;

// Target environment & architecture
def env : S<"env", "Target environment (win32|x64|amd64|arm32|arm64|ia64)">;
def win32 : F<"win32", "Target 32-bit x86 Windows">;
def x64 : F<"x64", "Target 64-bit x64 Windows">;
def amd64 : F<"amd64", "Target 64-bit x64 Windows">, Alias<x64>;
def arm32 : F<"arm32", "Target 32-bit ARM Windows">;
def arm64 : F<"arm64", "Target 64-bit ARM64 Windows">;
def char_mode : S<"char", "Specify C char signedness (signed|unsigned|ascii7)">;
def pack_zp : JS<"Zp", "Specify structure member packing alignment">;
def align : S<"align", "Specify structure member alignment">;
def pack : S<"pack", "Specify structure member packing">, Alias<align>;

// Preprocessor
def include_dir : JS<"I", "Add directory to include search path">;
def define : JS<"D", "Define preprocessor macro">;
def undef : JS<"U", "Undefine preprocessor macro">;
def no_cpp : F<"no_cpp", "Skip C preprocessing">;
def nocpp : F<"nocpp", "Skip C preprocessing">, Alias<no_cpp>;
def cpp_cmd : S<"cpp_cmd", "Specify C preprocessor executable">;
def cpp_opt : S<"cpp_opt", "Specify C preprocessor options">;
def no_def_idir : F<"no_def_idir", "Ignore default INCLUDE directories">;
def save_pp : F<"savePP", "Preserve temporary preprocessed file">;

// Stub / NDR / compatibility modes
def oicf : F<"Oicf", "Generate fully interpreted stubs (default)">;
def oif : F<"Oif", "Generate fully interpreted stubs">, Alias<oicf>;
def oi : F<"Oi", "Generate interpreted stubs">;
def oic : F<"Oic", "Generate interpreted stubs with extensions">;
def os : F<"Os", "Generate inline stubs">;
def robust : F<"robust", "Generate robust NDR marshaling descriptors">;
def no_robust : F<"no_robust", "Disable robust NDR descriptors">;
def syntax_check : F<"syntax_check", "Check syntax only without writing outputs">;
def zs : F<"Zs", "Check syntax only without writing outputs">, Alias<syntax_check>;
def ms_ext : F<"ms_ext", "Allow Microsoft IDL extensions (default)">;
def c_ext : F<"c_ext", "Allow C extensions (default)">;
def osf : F<"osf", "Strict OSF DCE compatibility mode">;
def ms_union : F<"ms_union", "Use NDR non-encapsulated union compatibility mode">;
def oldnames : F<"oldnames", "Allow legacy MIDL 1.0 naming conventions">;
def no_default_epv : F<"no_default_epv", "Do not generate a default entry-point vector">;
def use_epv : F<"use_epv", "Generate server-side entry-point vector">;
def no_format_opt : F<"no_format_opt", "Disable type format string optimization">;
def prefix : MultiArg<["/", "-"], "prefix", 2>,
             HelpText<"Specify prefix for client/server/switch/all routine names">;
def lcid : S<"lcid", "Specify locale ID for type library generation">;
def app_config : F<"app_config", "Allow ACF attributes inside IDL">;
def acf : S<"acf", "Specify Application Configuration File (.acf)">;
def no_acf : F<"no_acf", "Do not search for or read an ACF file">;
def mktyplib203 : F<"mktyplib203", "MkTypLib 2.03 compatibility mode">;
def target : S<"target", "Specify minimum target Windows version">;
def protocol : S<"protocol", "Specify NDR protocol (dce|ndr64|all)">;
def error_check : S<"error", "Specify stub error checking mode">;

// WinRT / MIDLRT
def winrt : F<"winrt", "Enable Windows Runtime (WinRT / MIDL 2.0 & 3.0) mode">;
def winmd : S<"winmd", "Specify output .winmd file name">;
def metadata_dir : S<"metadata_dir", "Specify directory containing reference .winmd files">;
def reference : S<"reference", "Reference an external .winmd metadata file">;
def ns_prefix : F<"ns_prefix", "Prefix generated WinRT C++ types with ABI:: namespace">;
def enum_class : F<"enum_class", "Emit C++11 enum class for WinRT enums">;
def nomidl : F<"nomidl", "Do not emit classic proxy/stub/IID outputs in /winrt mode">;
def nomd : F<"nomd", "Do not emit .winmd file in /winrt mode">;
