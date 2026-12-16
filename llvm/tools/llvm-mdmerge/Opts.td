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

// Input / Output
def input : S<"i", "Specify input .winmd file or directory">;
def input_colon : J<"i:", "Specify input .winmd file or directory">;
def output : S<"o", "Specify output directory for merged .winmd files">;
def output_colon : J<"o:", "Specify output directory for merged .winmd files">;
def depth : S<"n", "Specify namespace depth for output .winmd grouping">;
def depth_colon : J<"n:", "Specify namespace depth for output .winmd grouping">;

// Reference metadata & validation
def metadata_dir : S<"metadata_dir", "Specify directory containing reference .winmd metadata">;
def metadata_dir_colon : J<"metadata_dir:", "Specify directory containing reference .winmd metadata">;
def validate : F<"v", "Validate metadata type references">;
def partial : F<"partial", "Allow partial metadata merges with unresolved external references">;

// Filtering & diagnostics
def mdv : S<"mdv", "Specify metadata format version string">;
def mdv_colon : J<"mdv:", "Specify metadata format version string">;
def reject_dup : F<"rejectDuplicateTypes", "Fail if duplicate type definitions exist across inputs">;
def remove_internal : F<"removeInternal", "Strip types annotated with InternalAttribute">;
def keep_only_internal : F<"keepOnlyInternal", "Keep only types annotated with InternalAttribute">;
def create_public : F<"createPublicMetadata", "Create public SDK metadata by stripping internal types">;
def verbose : F<"verbose", "Enable verbose logging">;
