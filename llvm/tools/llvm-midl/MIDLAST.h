//===- MIDLAST.h - AST and shared types for llvm-midl -----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_MIDL_MIDLAST_H
#define LLVM_TOOLS_LLVM_MIDL_MIDLAST_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/WindowsGUID.h"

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
  bool NoAcf = false;
  bool NoLogo = false;
  bool NoStamp = false;
  bool Sal = false;
  bool SalLocal = false;
  bool WarnAsError = false;
  bool NoWarn = false;
  int WarnLevel = 1;
  std::optional<uint32_t> Lcid;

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
using Guid = llvm::WindowsGUID;

/// Parse a GUID string (accepting optional quotes or braces, strictly
/// rejecting `0x`/`+` prefixes via WindowsGUID::parse).
std::optional<Guid> parseMidlGuid(StringRef Raw);

/// Deterministic RFC 4122 UUIDv5 using the WinRT parameterized/default
/// interface namespace (11f47ad5-7b73-42c0-abae-878b1e16adee).
Guid computeWinRTUUIDv5(StringRef SignatureSeed);

struct SourceLoc {
  std::string File;
  unsigned Line = 1;
  unsigned Col = 1;
};

struct Attribute {
  std::string Name;
  std::vector<std::string> Args;
  SourceLoc Loc;
  SmallVector<bool, 4> ArgIsString;

  Attribute() = default;
  Attribute(std::string Name, std::vector<std::string> Args, SourceLoc Loc,
            SmallVector<bool, 4> ArgIsString = {})
      : Name(std::move(Name)), Args(std::move(Args)), Loc(std::move(Loc)),
        ArgIsString(std::move(ArgIsString)) {}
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
  bool IsVariadic = false;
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
struct EnumDecl;

struct FieldDecl {
  AttributeList Attrs;
  TypeRef Type;
  std::string Name;
  int BitWidth = -1;
  std::vector<int64_t> CaseValues;
  bool IsDefaultArm = false;
  std::shared_ptr<StructDecl> NestedStruct;
  std::shared_ptr<EnumDecl> NestedEnum;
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

enum class RpcHandleKind : uint8_t {
  Auto,
  Explicit,
  Implicit,
};

struct InterfaceDecl {
  AttributeList Attrs;
  std::string Name;
  std::string BaseName; // e.g. "IUnknown", "IDispatch", "IInspectable"
  std::string Namespace;
  RpcHandleKind HandleKind = RpcHandleKind::Auto;
  std::string ImplicitHandleType;
  std::string ImplicitHandleName;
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
  std::vector<std::string> ReferencedNames;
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

enum class WinMDTypeKind : uint8_t {
  Class,
  Interface,
  Struct,
  Enum,
  Delegate,
};

struct ReferencedWinMDType {
  std::string Namespace;
  std::string Name;
  std::string AssemblyName;
  uint16_t MajorVersion = 255;
  uint16_t MinorVersion = 255;
  uint16_t BuildNumber = 255;
  uint16_t RevisionNumber = 255;
  uint32_t AssemblyFlags = 0x200; // afContentType_WindowsRuntime
  WinMDTypeKind Kind = WinMDTypeKind::Class;

  bool isValueType() const {
    return Kind == WinMDTypeKind::Struct || Kind == WinMDTypeKind::Enum;
  }
};

struct SemanticDiag {
  bool IsError = false;
  std::string Code;
  SourceLoc Loc;
  std::string Message;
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

  // Imported symbols from external .winmd references (FullName -> metadata).
  StringMap<ReferencedWinMDType> ReferencedWinMDTypes;

  bool hasObjectInterfaces() const;
  bool hasRpcInterfaces() const;
  const InterfaceDecl *findInterface(StringRef Name) const;
  const ReferencedWinMDType *findReferencedWinMDType(StringRef Name,
                                                     StringRef CurNS = "") const;
};

//===----------------------------------------------------------------------===//
// Frontend & Emitter Entry Points
//===----------------------------------------------------------------------===//

using ImportReaderFn = std::function<Expected<std::string>(StringRef)>;

/// Parse preprocessed (or raw) IDL text into a MIDLUnit, resolving and parsing
/// imported .idl files when available on disk.
Expected<MIDLUnit>
parseIDL(StringRef SourceText, StringRef Filename, const MidlOptions &Opts,
         ImportReaderFn ImportReader = nullptr,
         const StringMap<ReferencedWinMDType> *PreloadedWinMDTypes = nullptr);

/// Parse an Application Configuration File (.acf) and merge attributes onto
/// existing interfaces, methods, parameters, and typedefs in Unit.
Error parseACF(StringRef AcfText, StringRef Filename, MIDLUnit &Unit);

/// Perform semantic validation on non-imported declarations in Unit.
std::vector<SemanticDiag> validateMIDLUnit(const MIDLUnit &Unit,
                                           const MidlOptions &Opts);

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

/// Count non-[call_as] vtable methods directly declared on an interface.
uint32_t countVtblMethods(const InterfaceDecl &Itf);

/// Compute inherited vtable slot count and inheritance depth for a base
/// interface name (handling IUnknown=3/1, IDispatch=7/2, IInspectable=6/2,
/// and user-defined interfaces in Unit with cycle protection).
std::pair<uint32_t, uint32_t>
computeBaseInterfaceSlots(const MIDLUnit &Unit, StringRef BaseName);

/// Resolve a file name relative to an owning file, explicit search directories,
/// optional environment variable path lists, and optionally System32.
std::optional<std::string>
resolveSearchPath(StringRef Filename, StringRef RelativeToFile,
                  ArrayRef<std::string> SearchDirs, ArrayRef<StringRef> EnvVars,
                  bool IncludeSystem32 = false);

} // namespace midl
} // namespace llvm

#endif // LLVM_TOOLS_LLVM_MIDL_MIDLAST_H
