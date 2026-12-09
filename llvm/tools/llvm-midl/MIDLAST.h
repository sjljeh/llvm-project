//===- MIDLAST.h - AST and shared types for llvm-midl -----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_MIDL_MIDLAST_H
#define LLVM_TOOLS_LLVM_MIDL_MIDLAST_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace llvm {
namespace midl {

enum class TargetEnv {
  Win32,
  X64,
  Arm32,
  Arm64,
  IA64,
};

struct MidlOptions {
  std::string InputFile;
  std::string OutDir;
  std::string HeaderFile;
  std::string IidFile;
  std::string ProxyFile;
  std::string DllDataFile;
  std::string TlbFile;
  std::string CStubFile;
  std::string SStubFile;
  std::string CStructOutFile;
  std::string WinMDFile;
  std::string AcfFile;
  std::string DiagOutFile;

  TargetEnv Env = TargetEnv::X64;
  std::string CharMode = "unsigned";
  std::string Protocol = "dce";
  std::string TargetSystem = "NT60";
  uint32_t PackAlign = 8;

  bool NoCpp = false;
  bool NoDefInclude = false;
  bool SavePP = false;
  std::string CppCmd;
  std::string CppOpt;
  std::vector<std::string> IncludeDirs;
  std::vector<std::string> Defines;
  std::vector<std::string> Undefs;

  bool NoTlb = false;
  bool DefineGuids = false;
  bool SyntaxCheckOnly = false;
  bool EmitClientStub = true;
  bool EmitServerStub = true;
  bool Robust = true;
  bool NoLogo = false;
  bool NoStamp = false;
  bool Sal = false;
  bool SalLocal = false;
  bool WarnAsError = false;
  bool NoWarn = false;
  int WarnLevel = 1;

  // WinRT options
  bool WinRT = false;
  bool NsPrefix = false;
  bool EnumClass = false;
  bool NoMidl = false;
  bool NoMD = false;
  std::vector<std::string> MetadataDirs;
  std::vector<std::string> References;
};

/// 128-bit COM/WinRT GUID (RFC 4122 / Windows GUID representation).
struct Guid {
  uint32_t Data1 = 0;
  uint16_t Data2 = 0;
  uint16_t Data3 = 0;
  std::array<uint8_t, 8> Data4 = {};

  bool isZero() const;
  /// Format as lowercase canonical "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx".
  std::string toString() const;
  /// Format as C initializer list "0x...,0x...,0x...,0x..,0x..,..."
  std::string toMacroArgs() const;
  /// Raw 16 bytes in Windows mixed-endian layout (Data1/2/3 LE, Data4 BE).
  std::array<uint8_t, 16> toWindowsBytes() const;

  static std::optional<Guid> parse(StringRef S);
  /// Deterministic RFC 4122 UUIDv5 using the WinRT parameterized/default
  /// interface namespace (11f47ad5-7b73-42c0-abae-878b1e16adee).
  static Guid computeWinRTUUIDv5(StringRef SignatureSeed);
};

struct SourceLoc {
  std::string File;
  unsigned Line = 1;
  unsigned Col = 1;
};

struct Attribute {
  std::string Name;
  std::vector<std::string> Args;
  SourceLoc Loc;
};

struct AttributeList {
  std::vector<Attribute> Items;

  bool has(StringRef Name) const;
  const Attribute *find(StringRef Name) const;
  std::optional<std::string> getFirstArg(StringRef Name) const;
  std::optional<Guid> getUuid() const;
  std::pair<uint16_t, uint16_t> getVersion() const;
};

struct TypeRef {
  bool IsConst = false;
  bool IsUnsigned = false;
  bool IsSigned = false;
  bool IsStructTag = false;
  bool IsEnumTag = false;
  bool IsUnionTag = false;
  bool IsSafeArray = false;
  std::string BaseName;       // e.g. "long", "HRESULT", "MyPoint", "Contoso.Demo.Vec2"
  std::string WinMDOverrideBase; // e.g. runtimeclass name when ABI header uses I<Class>
  std::vector<TypeRef> GenericArgs; // e.g. IVector<Int32>
  int PointerDepth = 0;
  bool IsArray = false;
  std::string ArraySizeExpr;
  std::vector<std::string> ArrayDims; // multi-dim arrays, e.g. {"4", "4"}

  /// Render C/C++ type spelling for classic or WinRT headers.
  std::string toCType(bool WinRT = false, bool NsPrefix = false,
                      bool IsCpp = true, StringRef CurNamespace = "") const;
  /// Render canonical WinRT type name for UUIDv5 seed generation.
  std::string toWinRTSeedType(StringRef CurNamespace = "") const;
};

struct ParamDecl {
  AttributeList Attrs;
  TypeRef Type;
  std::string Name;
  SourceLoc Loc;
};

struct MethodDecl {
  AttributeList Attrs;
  TypeRef ReturnType;
  std::string Name;
  std::vector<ParamDecl> Params;
  bool IsConstructor = false;
  SourceLoc Loc;

  /// Effective C/C++ method name (adds get_/put_/putref_ for COM properties).
  std::string getEffectiveName() const;
};

struct PropertyDecl {
  AttributeList Attrs;
  TypeRef Type;
  std::string Name;
  bool HasGetter = true;
  bool HasSetter = false;
  SourceLoc Loc;
};

struct EventDecl {
  AttributeList Attrs;
  TypeRef HandlerType;
  std::string Name;
  SourceLoc Loc;
};

struct StructDecl;

struct FieldDecl {
  AttributeList Attrs;
  TypeRef Type;
  std::string Name;
  int BitWidth = -1;
  std::shared_ptr<StructDecl> NestedStruct;
  SourceLoc Loc;
};

struct EnumeratorDecl {
  std::string Name;
  int64_t Value = 0;
  bool HasExplicitValue = false;
  SourceLoc Loc;
};

struct EnumDecl {
  AttributeList Attrs;
  std::string Name;
  std::string TypedefName;
  std::string Namespace;
  bool IsImported = false;
  std::vector<EnumeratorDecl> Values;
  SourceLoc Loc;

  std::string effectiveName() const {
    return TypedefName.empty() ? Name : TypedefName;
  }
};

struct StructDecl {
  AttributeList Attrs;
  std::string Name;
  std::string TypedefName;
  std::string Namespace;
  bool IsUnion = false;
  bool IsImported = false;
  bool IsEncapsulatedUnion = false;
  TypeRef SwitchType;
  std::string SwitchName;
  std::string UnionMemberName;
  std::vector<FieldDecl> Fields;
  SourceLoc Loc;

  std::string effectiveName() const {
    return TypedefName.empty() ? Name : TypedefName;
  }
};

struct TypedefDecl {
  AttributeList Attrs;
  TypeRef Underlying;
  std::string Name;
  std::string Namespace;
  bool IsImported = false;
  bool IsFuncPtr = false;
  std::string CallConv;
  std::vector<ParamDecl> FuncParams;
  SourceLoc Loc;
};

struct ConstDecl {
  AttributeList Attrs;
  TypeRef Type;
  std::string Name;
  std::string ValueExpr;
  std::string Namespace;
  bool IsImported = false;
  SourceLoc Loc;
};

struct InterfaceDecl {
  AttributeList Attrs;
  std::string Name;
  std::string BaseName; // e.g. "IUnknown", "IDispatch", "IInspectable"
  std::string Namespace;
  bool IsDispInterface = false;
  bool IsForwardDecl = false;
  bool IsImported = false;
  bool IsSynthesizedDefault = false;
  bool IsSynthesizedFactory = false;
  bool IsSynthesizedStatics = false;
  std::string SynthesizedForClass;
  std::string SeedComment;
  std::vector<TypeRef> RequiredInterfaces;
  std::vector<MethodDecl> Methods;
  std::vector<PropertyDecl> Properties;
  std::vector<EventDecl> Events;
  std::vector<FieldDecl> DispProperties;
  SourceLoc Loc;

  bool isObjectInterface() const {
    return IsDispInterface || Attrs.has("object") || !BaseName.empty();
  }
};

struct CoClassInterfaceRef {
  AttributeList Attrs;
  std::string InterfaceName;
  bool IsDispInterface = false;
};

struct CoClassDecl {
  AttributeList Attrs;
  std::string Name;
  std::string Namespace;
  bool IsImported = false;
  std::vector<CoClassInterfaceRef> Interfaces;
  SourceLoc Loc;
};

struct RuntimeClassDecl {
  struct MemberOrderItem {
    enum Kind { Method, Property, Event } ItemKind;
    size_t Index = 0;
  };

  AttributeList Attrs;
  std::string Name;
  std::string BaseName;
  std::string Namespace;
  bool IsForwardDecl = false;
  bool IsImported = false;
  std::vector<CoClassInterfaceRef> ImplementedInterfaces;
  // MIDL 3.0 inline members (lowered into synthesized exclusive default,
  // statics, and factory interfaces by WinRT lowering pass).
  std::vector<MethodDecl> Constructors;
  std::vector<MethodDecl> Methods;
  std::vector<PropertyDecl> Properties;
  std::vector<EventDecl> Events;
  std::vector<MemberOrderItem> MemberOrder;
  SourceLoc Loc;
};

struct DelegateDecl {
  AttributeList Attrs;
  TypeRef ReturnType;
  std::string Name;
  std::string Namespace;
  bool IsImported = false;
  std::string SeedComment;
  std::vector<ParamDecl> Params;
  SourceLoc Loc;
};

struct ApiContractDecl {
  AttributeList Attrs;
  std::string Name;
  std::string Namespace;
  bool IsImported = false;
  SourceLoc Loc;
};

struct ModuleDecl {
  AttributeList Attrs;
  std::string Name;
  bool IsImported = false;
  std::vector<ConstDecl> Constants;
  std::vector<MethodDecl> Functions;
  SourceLoc Loc;
};

struct CppQuoteDecl {
  std::string Text;
  bool IsImported = false;
  SourceLoc Loc;
};

struct LibraryDecl {
  AttributeList Attrs;
  std::string Name;
  std::vector<std::string> ImportLibs;
  std::vector<EnumDecl> Enums;
  std::vector<StructDecl> Structs;
  std::vector<TypedefDecl> Typedefs;
  std::vector<ConstDecl> Constants;
  std::vector<InterfaceDecl> Interfaces;
  std::vector<CoClassDecl> CoClasses;
  std::vector<ModuleDecl> Modules;
  SourceLoc Loc;
};

/// Ordered top-level item reference so header emission preserves declaration
/// order (enums, structs, typedefs, cpp_quotes, interfaces, libraries, etc.).
enum class TopLevelKind {
  CppQuote,
  Enum,
  Struct,
  Typedef,
  Const,
  Interface,
  CoClass,
  RuntimeClass,
  Delegate,
  ApiContract,
  Module,
  Library,
};

struct TopLevelItem {
  TopLevelKind Kind;
  size_t Index;
};

/// Complete parsed IDL translation unit.
struct MIDLUnit {
  std::string SourceFile;
  std::vector<std::string> Imports; // import "foo.idl";
  std::vector<CppQuoteDecl> CppQuotes;
  std::vector<EnumDecl> Enums;
  std::vector<StructDecl> Structs;
  std::vector<TypedefDecl> Typedefs;
  std::vector<ConstDecl> Constants;
  std::vector<InterfaceDecl> Interfaces;
  std::vector<CoClassDecl> CoClasses;
  std::vector<RuntimeClassDecl> RuntimeClasses;
  std::vector<DelegateDecl> Delegates;
  std::vector<ApiContractDecl> ApiContracts;
  std::vector<ModuleDecl> Modules;
  std::vector<LibraryDecl> Libraries;
  std::vector<TopLevelItem> Order;

  // Imported symbols from external .winmd references (namespace.name -> kind).
  std::vector<std::string> ReferencedWinMDTypes;

  bool hasObjectInterfaces() const;
  bool hasRpcInterfaces() const;
  const InterfaceDecl *findInterface(StringRef Name) const;
};

//===----------------------------------------------------------------------===//
// Frontend & Emitter Entry Points
//===----------------------------------------------------------------------===//

using ImportReaderFn = std::function<Expected<std::string>(StringRef)>;

/// Parse preprocessed (or raw) IDL text into a MIDLUnit, resolving and parsing
/// imported .idl files when available on disk.
Expected<MIDLUnit> parseIDL(StringRef SourceText, StringRef Filename,
                            const MidlOptions &Opts,
                            ImportReaderFn ImportReader = nullptr);

/// Lower MIDL 3.0 runtimeclass inline members into synthesized exclusive
/// default interfaces with deterministic RFC 4122 UUIDv5s.
void lowerWinRTUnit(MIDLUnit &Unit, const MidlOptions &Opts);

/// Emit classic COM/RPC or WinRT C/C++ header (.h).
std::string emitHeader(const MIDLUnit &Unit, const MidlOptions &Opts,
                       StringRef HeaderBasename);

/// Emit IID/CLSID/LIBID/DIID C definitions (_i.c).
std::string emitIIDFile(const MIDLUnit &Unit, const MidlOptions &Opts);

/// Emit COM proxy/stub C file (_p.c).
std::string emitProxyFile(const MIDLUnit &Unit, const MidlOptions &Opts,
                          StringRef HeaderFilename, StringRef Stem);

/// Emit COM dlldata.c file.
std::string emitDllDataFile(const MIDLUnit &Unit, StringRef Stem);

/// Emit RPC client stub (_c.c).
std::string emitRpcClientStub(const MIDLUnit &Unit, const MidlOptions &Opts,
                              StringRef HeaderFilename, StringRef Stem);

/// Emit RPC server stub (_s.c).
std::string emitRpcServerStub(const MIDLUnit &Unit, const MidlOptions &Opts,
                              StringRef HeaderFilename, StringRef Stem);

/// Emit binary MSFT v2 Type Library (.tlb).
Expected<std::vector<uint8_t>> emitTypeLib(const MIDLUnit &Unit,
                                           const MidlOptions &Opts);

/// Emit binary WindowsRuntime 1.4 PE32 .winmd file.
Expected<std::vector<uint8_t>> emitWinMD(const MIDLUnit &Unit,
                                         const MidlOptions &Opts,
                                         StringRef AssemblyName);

/// Return the MSVC architecture guard macro for TargetEnv.
StringRef getArchGuardMacro(TargetEnv Env);

/// Return pointer size in bytes (4 for win32/arm32, 8 for x64/arm64/ia64).
uint32_t getPointerSize(TargetEnv Env);

} // namespace midl
} // namespace llvm

#endif // LLVM_TOOLS_LLVM_MIDL_MIDLAST_H
