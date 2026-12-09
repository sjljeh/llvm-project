include "llvm/Option/OptParser.td"

class F<string name, string help> :
    Flag<["-", "/"], name>, HelpText<help>;
class S<string name, string help> :
    Separate<["-", "/"], name>, HelpText<help>;
class J<string name, string help> :
    Joined<["-", "/"], name>, HelpText<help>;

// Help
def help : F<"?", "Display available options">;
def help_h : F<"h", "Display available options">, Alias<help>;
def help_long : F<"help", "Display available options">, Alias<help>;
def help_dash : Flag<["--"], "help">, Alias<help>;

// Binary MOF output
def binary_out_colon : J<"B:", "Compile MOF to a binary MOF (.bmf) file">;
def binary_out : S<"B", "Compile MOF to a binary MOF (.bmf) file">;

// Validation modes
def check : F<"check", "Perform syntax check only">;
def wmi : F<"WMI", "Perform WMI driver MOF validation">;
def autorecover : F<"autorecover", "Add file to autorecover list (accepted for compatibility)">;
def nologo : F<"nologo", "Suppress startup banner">;

// Localization / Amendment splitting
def amendment_colon : J<"Amendment:", "Split MOF into language-neutral and localized amended files for <locale>">;
def amendment : S<"Amendment", "Split MOF into language-neutral and localized amended files for <locale>">;
def mof_out_colon : J<"MOF:", "Output path for language-neutral MOF file">;
def mof_out : S<"MOF", "Output path for language-neutral MOF file">;
def mfl_out_colon : J<"MFL:", "Output path for localized amended MFL file">;
def mfl_out : S<"MFL", "Output path for localized amended MFL file">;

// Namespace and include search paths
def namespace_colon : J<"N:", "Specify default WMI namespace (default: root\\default)">;
def namespace_sep : S<"N", "Specify default WMI namespace (default: root\\default)">;
def include_colon : J<"I:", "Add directory to #pragma include search path">;
def include_sep : S<"I", "Add directory to #pragma include search path">;

// Repository / compatibility flags (accepted cleanly in offline mode)
def class_mode_colon : J<"class:", "Class update mode (createonly, forceupdate, safeupdate, updateonly)">;
def instance_mode_colon : J<"instance:", "Instance update mode (createonly, updateonly)">;
def er_colon : J<"ER:", "Extract binary MOF from a named resource (accepted for compatibility)">;
def er_sep : S<"ER", "Extract binary MOF from a named resource (accepted for compatibility)">;
def locale_colon : J<"L:", "Specify default locale">;
def locale_sep : S<"L", "Specify default locale">;
def user_colon : J<"U:", "User name (ignored in offline mode)">;
def pass_colon : J<"P:", "Password (ignored in offline mode)">;
def auth_colon : J<"A:", "Authority (ignored in offline mode)">;
