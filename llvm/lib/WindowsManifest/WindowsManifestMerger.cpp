//===-- WindowsManifestMerger.cpp ------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// This file implements the .manifest merger class.
//
//===---------------------------------------------------------------------===//

#include "llvm/WindowsManifest/WindowsManifestMerger.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Config/config.h"
#include "llvm/Support/Base64.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/SHA1.h"
#include "llvm/Support/WindowsGUID.h"

#include <optional>

#if LLVM_ENABLE_LIBXML2
#include <libxml/xmlreader.h>
#if defined(LIBXML_C14N_ENABLED)
#include <libxml/c14n.h>
#endif
#endif

#define TO_XML_CHAR(X) reinterpret_cast<const unsigned char *>(X)
#define FROM_XML_CHAR(X) reinterpret_cast<const char *>(X)

using namespace llvm;
using namespace windows_manifest;

char WindowsManifestError::ID = 0;

WindowsManifestError::WindowsManifestError(const Twine &Msg) : Msg(Msg.str()) {}

void WindowsManifestError::log(raw_ostream &OS) const { OS << Msg; }

class WindowsManifestMerger::WindowsManifestMergerImpl {
public:
  Error merge(MemoryBufferRef Manifest);
  Expected<std::unique_ptr<MemoryBuffer>> getMergedManifest(bool Canonicalize);
  Error updateFileHashes(StringRef SearchDir);
  Error validateFileHashes(StringRef SearchDir) const;
  Error validateManifest() const;
  Error checkForDuplicates() const;

private:
  static void errorCallback(void *Ctx, const char *Format, ...);
  Error getParseError();
#if LLVM_ENABLE_LIBXML2
  struct XmlDeleter {
    void operator()(xmlChar *Ptr) { xmlFree(Ptr); }
    void operator()(xmlDoc *Ptr) { xmlFreeDoc(Ptr); }
  };
  xmlDocPtr CombinedDoc = nullptr;
  std::vector<std::unique_ptr<xmlDoc, XmlDeleter>> MergedDocs;
  bool Merged = false;
  int BufferSize = 0;
  std::unique_ptr<xmlChar, XmlDeleter> Buffer;
  std::string CanonicalBuffer;
#endif
  bool ParseErrorOccurred = false;
};

#if LLVM_ENABLE_LIBXML2

static constexpr std::pair<StringLiteral, StringLiteral> MtNsHrefsPrefixes[] = {
    {"urn:schemas-microsoft-com:asm.v1", "ms_asmv1"},
    {"urn:schemas-microsoft-com:asm.v2", "ms_asmv2"},
    {"urn:schemas-microsoft-com:asm.v3", "ms_asmv3"},
    {"http://schemas.microsoft.com/SMI/2005/WindowsSettings",
     "ms_windowsSettings"},
    {"urn:schemas-microsoft-com:compatibility.v1", "ms_compatibilityv1"},
    {"http://schemas.microsoft.com/SMI/2011/WindowsSettings",
     "ms_windowsSettings2011"},
    {"http://schemas.microsoft.com/SMI/2016/WindowsSettings",
     "ms_windowsSettings2016"},
    {"http://schemas.microsoft.com/SMI/2017/WindowsSettings",
     "ms_windowsSettings2017"},
    {"http://schemas.microsoft.com/SMI/2019/WindowsSettings",
     "ms_windowsSettings2019"},
    {"http://schemas.microsoft.com/SMI/2020/WindowsSettings",
     "ms_windowsSettings2020"},
    {"urn:schemas-microsoft-com:winrt.v1", "ms_winrtv1"}};

static bool xmlStringsEqual(const unsigned char *A, const unsigned char *B) {
  // Handle null pointers.  Comparison of 2 null pointers returns true because
  // this indicates the prefix of a default namespace.
  if (!A || !B)
    return A == B;
  return strcmp(FROM_XML_CHAR(A), FROM_XML_CHAR(B)) == 0;
}

static bool isMergeableElement(const unsigned char *ElementName) {
  for (StringRef S :
       {"application", "assembly", "assemblyIdentity", "compatibility",
        "noInherit", "requestedExecutionLevel", "requestedPrivileges",
        "security", "trustInfo", "windowsSettings"}) {
    if (S == FROM_XML_CHAR(ElementName)) {
      return true;
    }
  }
  return false;
}

static xmlNodePtr getChildWithName(xmlNodePtr Parent,
                                   const unsigned char *ElementName) {
  for (xmlNodePtr Child = Parent->children; Child; Child = Child->next) {
    if (xmlStringsEqual(Child->name, ElementName)) {
      return Child;
    }
  }
  return nullptr;
}

static xmlAttrPtr getAttribute(xmlNodePtr Node,
                               const unsigned char *AttributeName) {
  for (xmlAttrPtr Attribute = Node->properties; Attribute != nullptr;
       Attribute = Attribute->next) {
    if (xmlStringsEqual(Attribute->name, AttributeName)) {
      return Attribute;
    }
  }
  return nullptr;
}

// Check if namespace specified by HRef1 overrides that of HRef2.
static bool namespaceOverrides(const unsigned char *HRef1,
                               const unsigned char *HRef2) {
  auto HRef1Position = llvm::find_if(
      MtNsHrefsPrefixes, [=](const std::pair<StringRef, StringRef> &Element) {
        return xmlStringsEqual(HRef1, TO_XML_CHAR(Element.first.data()));
      });
  auto HRef2Position = llvm::find_if(
      MtNsHrefsPrefixes, [=](const std::pair<StringRef, StringRef> &Element) {
        return xmlStringsEqual(HRef2, TO_XML_CHAR(Element.first.data()));
      });
  return HRef1Position < HRef2Position;
}

// Search for prefix-defined namespace specified by HRef, starting on Node and
// continuing recursively upwards.  Returns the namespace or nullptr if not
// found.
static xmlNsPtr search(const unsigned char *HRef, xmlNodePtr Node) {
  for (xmlNsPtr Def = Node->nsDef; Def; Def = Def->next) {
    if (Def->prefix && xmlStringsEqual(Def->href, HRef)) {
      return Def;
    }
  }
  if (Node->parent) {
    return search(HRef, Node->parent);
  }
  return nullptr;
}

// Return the prefix that corresponds to the HRef.  If HRef is not a recognized
// URI, then just return the HRef itself to use as the prefix.
static const unsigned char *getPrefixForHref(const unsigned char *HRef) {
  for (auto &Ns : MtNsHrefsPrefixes) {
    if (xmlStringsEqual(HRef, TO_XML_CHAR(Ns.first.data()))) {
      return TO_XML_CHAR(Ns.second.data());
    }
  }
  return HRef;
}

// Search for prefix-defined namespace specified by HRef, starting on Node and
// continuing recursively upwards.  If it is found, then return it.  If it is
// not found, then prefix-define that namespace on the node and return a
// reference to it.
static Expected<xmlNsPtr> searchOrDefine(const unsigned char *HRef,
                                         xmlNodePtr Node) {
  if (xmlNsPtr Def = search(HRef, Node))
    return Def;
  if (xmlNsPtr Def = xmlNewNs(Node, HRef, getPrefixForHref(HRef)))
    return Def;
  return make_error<WindowsManifestError>("failed to create new namespace");
}

// Set the namespace of OrigionalAttribute on OriginalNode to be that of
// AdditionalAttribute's.
static Error copyAttributeNamespace(xmlAttrPtr OriginalAttribute,
                                    xmlNodePtr OriginalNode,
                                    xmlAttrPtr AdditionalAttribute) {

  Expected<xmlNsPtr> ExplicitOrError =
      searchOrDefine(AdditionalAttribute->ns->href, OriginalNode);
  if (!ExplicitOrError)
    return ExplicitOrError.takeError();
  OriginalAttribute->ns = std::move(ExplicitOrError.get());
  return Error::success();
}

// Return the corresponding namespace definition for the prefix, defined on the
// given Node.  Returns nullptr if there is no such definition.
static xmlNsPtr getNamespaceWithPrefix(const unsigned char *Prefix,
                                       xmlNodePtr Node) {
  if (Node == nullptr)
    return nullptr;
  for (xmlNsPtr Def = Node->nsDef; Def; Def = Def->next) {
    if (xmlStringsEqual(Def->prefix, Prefix)) {
      return Def;
    }
  }
  return nullptr;
}

// Search for the closest inheritable default namespace, starting on (and
// including) the Node and traveling upwards through parent nodes.  Returns
// nullptr if there are no inheritable default namespaces.
static xmlNsPtr getClosestDefault(xmlNodePtr Node) {
  if (xmlNsPtr Ret = getNamespaceWithPrefix(nullptr, Node))
    return Ret;
  if (Node->parent == nullptr)
    return nullptr;
  return getClosestDefault(Node->parent);
}

// Merge the attributes of AdditionalNode into OriginalNode.  If attributes
// with identical types are present, they are not duplicated but rather if
// their values are not consistent and error is thrown.  In addition, the
// higher priority namespace is used for each attribute, EXCEPT in the case
// of merging two default namespaces and the lower priority namespace
// definition occurs closer than the higher priority one.
static Error mergeAttributes(xmlNodePtr OriginalNode,
                             xmlNodePtr AdditionalNode) {
  xmlNsPtr ClosestDefault = getClosestDefault(OriginalNode);
  for (xmlAttrPtr Attribute = AdditionalNode->properties; Attribute;
       Attribute = Attribute->next) {
    if (xmlAttrPtr OriginalAttribute =
            getAttribute(OriginalNode, Attribute->name)) {
      if (!xmlStringsEqual(OriginalAttribute->children->content,
                           Attribute->children->content)) {
        return make_error<WindowsManifestError>(
            Twine("conflicting attributes for ") +
            FROM_XML_CHAR(OriginalNode->name));
      }
      if (!Attribute->ns) {
        continue;
      }
      if (!OriginalAttribute->ns) {
        if (auto E = copyAttributeNamespace(OriginalAttribute, OriginalNode,
                                            Attribute)) {
          return E;
        }
        continue;
      }
      if (namespaceOverrides(OriginalAttribute->ns->href,
                             Attribute->ns->href)) {
        // In this case, the original attribute has a higher priority namespace
        // than the incomiing attribute, however the namespace definition of
        // the lower priority namespace occurs first traveling upwards in the
        // tree.  Therefore the lower priority namespace is applied.
        if (!OriginalAttribute->ns->prefix && !Attribute->ns->prefix &&
            ClosestDefault &&
            xmlStringsEqual(Attribute->ns->href, ClosestDefault->href)) {
          if (auto E = copyAttributeNamespace(OriginalAttribute, OriginalNode,
                                              Attribute)) {
            return E;
          }
          continue;
        }
        continue;
        // This covers the case where the incoming attribute has the higher
        // priority.  The higher priority namespace is applied in all cases
        // EXCEPT when both of the namespaces are default inherited, and the
        // closest inherited default is the lower priority one.
      }
      if (Attribute->ns->prefix || OriginalAttribute->ns->prefix ||
          (ClosestDefault && !xmlStringsEqual(OriginalAttribute->ns->href,
                                              ClosestDefault->href))) {
        if (auto E = copyAttributeNamespace(OriginalAttribute, OriginalNode,
                                            Attribute)) {
          return E;
        }
        continue;
      }
      continue;
    }
    // If the incoming attribute is not already found on the node, append it
    // to the end of the properties list.  Also explicitly apply its
    // namespace as a prefix because it might be contained in a separate
    // namespace that doesn't use the attribute.
    xmlAttrPtr NewProp =
        xmlNewProp(OriginalNode, Attribute->name, Attribute->children->content);
    if (Attribute->ns) {
      Expected<xmlNsPtr> ExplicitOrError =
          searchOrDefine(Attribute->ns->href, OriginalNode);
      if (!ExplicitOrError)
        return ExplicitOrError.takeError();
      NewProp->ns = std::move(ExplicitOrError.get());
    }
  }
  return Error::success();
}

// Given two nodes, return the one with the higher priority namespace.
static xmlNodePtr getDominantNode(xmlNodePtr Node1, xmlNodePtr Node2) {

  if (!Node1 || !Node1->ns)
    return Node2;
  if (!Node2 || !Node2->ns)
    return Node1;
  if (namespaceOverrides(Node1->ns->href, Node2->ns->href))
    return Node1;
  return Node2;
}

// Checks if this Node's namespace is inherited or one it defined itself.
static bool hasInheritedNs(xmlNodePtr Node) {
  return Node->ns && Node->ns != getNamespaceWithPrefix(Node->ns->prefix, Node);
}

// Check if this Node's namespace is a default namespace that it inherited, as
// opposed to defining itself.
static bool hasInheritedDefaultNs(xmlNodePtr Node) {
  return hasInheritedNs(Node) && Node->ns->prefix == nullptr;
}

// Check if this Node's namespace is a default namespace it defined itself.
static bool hasDefinedDefaultNamespace(xmlNodePtr Node) {
  return Node->ns && (Node->ns == getNamespaceWithPrefix(nullptr, Node));
}

// For the given explicit prefix-definition of a namespace, travel downwards
// from a node recursively, and for every implicit, inherited default usage of
// that namespace replace it with that explicit prefix use.  This is important
// when namespace overriding occurs when merging, so that elements unique to a
// namespace will still stay in that namespace.
static void explicateNamespace(xmlNsPtr PrefixDef, xmlNodePtr Node) {
  // If a node as its own default namespace definition it clearly cannot have
  // inherited the given default namespace, and neither will any of its
  // children.
  if (hasDefinedDefaultNamespace(Node))
    return;
  if (Node->ns && xmlStringsEqual(Node->ns->href, PrefixDef->href) &&
      hasInheritedDefaultNs(Node))
    Node->ns = PrefixDef;
  for (xmlAttrPtr Attribute = Node->properties; Attribute;
       Attribute = Attribute->next) {
    if (Attribute->ns &&
        xmlStringsEqual(Attribute->ns->href, PrefixDef->href)) {
      Attribute->ns = PrefixDef;
    }
  }
  for (xmlNodePtr Child = Node->children; Child; Child = Child->next) {
    explicateNamespace(PrefixDef, Child);
  }
}

// Perform the namespace merge between two nodes.
static Error mergeNamespaces(xmlNodePtr OriginalNode,
                             xmlNodePtr AdditionalNode) {
  // Save the original default namespace definition in case the incoming node
  // overrides it.
  const unsigned char *OriginalDefinedDefaultHref = nullptr;
  if (xmlNsPtr OriginalDefinedDefaultNs =
          getNamespaceWithPrefix(nullptr, OriginalNode)) {
    OriginalDefinedDefaultHref = xmlStrdup(OriginalDefinedDefaultNs->href);
  }
  const unsigned char *NewDefinedDefaultHref = nullptr;
  // Copy all namespace definitions.  There can only be one default namespace
  // definition per node, so the higher priority one takes precedence in the
  // case of collision.
  for (xmlNsPtr Def = AdditionalNode->nsDef; Def; Def = Def->next) {
    if (xmlNsPtr OriginalNsDef =
            getNamespaceWithPrefix(Def->prefix, OriginalNode)) {
      if (!Def->prefix) {
        if (namespaceOverrides(Def->href, OriginalNsDef->href)) {
          NewDefinedDefaultHref = TO_XML_CHAR(strdup(FROM_XML_CHAR(Def->href)));
        }
      } else if (!xmlStringsEqual(OriginalNsDef->href, Def->href)) {
        return make_error<WindowsManifestError>(
            Twine("conflicting namespace definitions for ") +
            FROM_XML_CHAR(Def->prefix));
      }
    } else {
      xmlNsPtr NewDef = xmlCopyNamespace(Def);
      NewDef->next = OriginalNode->nsDef;
      OriginalNode->nsDef = NewDef;
    }
  }

  // Check whether the original node or the incoming node has the higher
  // priority namespace.  Depending on which one is dominant, we will have
  // to recursively apply namespace changes down to children of the original
  // node.
  xmlNodePtr DominantNode = getDominantNode(OriginalNode, AdditionalNode);
  xmlNodePtr NonDominantNode =
      DominantNode == OriginalNode ? AdditionalNode : OriginalNode;
  if (DominantNode == OriginalNode) {
    if (OriginalDefinedDefaultHref) {
      xmlNsPtr NonDominantDefinedDefault =
          getNamespaceWithPrefix(nullptr, NonDominantNode);
      // In this case, both the nodes defined a default namespace.  However
      // the lower priority node ended up having a higher priority default
      // definition.  This can occur if the higher priority node is prefix
      // namespace defined.  In this case we have to define an explicit
      // prefix for the overridden definition and apply it to all children
      // who relied on that definition.
      if (NonDominantDefinedDefault &&
          namespaceOverrides(NonDominantDefinedDefault->href,
                             OriginalDefinedDefaultHref)) {
        Expected<xmlNsPtr> EC =
            searchOrDefine(OriginalDefinedDefaultHref, DominantNode);
        if (!EC) {
          return EC.takeError();
        }
        xmlNsPtr PrefixDominantDefinedDefault = std::move(EC.get());
        explicateNamespace(PrefixDominantDefinedDefault, DominantNode);
      }
      // In this case the node with a higher priority namespace did not have a
      // default namespace definition, but the lower priority node did.  In this
      // case the new default namespace definition is copied.  A side effect of
      // this is that all children will suddenly find themselves in a different
      // default namespace.  To maintain correctness we need to ensure that all
      // children now explicitly refer to the namespace that they had previously
      // implicitly inherited.
    } else if (getNamespaceWithPrefix(nullptr, NonDominantNode)) {
      if (DominantNode->parent) {
        if (xmlNsPtr ClosestDefault = getClosestDefault(DominantNode->parent)) {
          Expected<xmlNsPtr> EC =
              searchOrDefine(ClosestDefault->href, DominantNode);
          if (!EC) {
            return EC.takeError();
          }
          xmlNsPtr ExplicitDefault = std::move(EC.get());
          explicateNamespace(ExplicitDefault, DominantNode);
        }
      }
    }
  } else {
    // Covers case where the incoming node has a default namespace definition
    // that overrides the original node's namespace.  This always leads to
    // the original node receiving that new default namespace.
    if (hasDefinedDefaultNamespace(DominantNode)) {
      NonDominantNode->ns = getNamespaceWithPrefix(nullptr, NonDominantNode);
    } else {
      // This covers the case where the incoming node either has a prefix
      // namespace, or an inherited default namespace.  Since the namespace
      // may not yet be defined in the original tree we do a searchOrDefine
      // for it, and then set the namespace equal to it.
      Expected<xmlNsPtr> EC =
          searchOrDefine(DominantNode->ns->href, NonDominantNode);
      if (!EC) {
        return EC.takeError();
      }
      xmlNsPtr Explicit = std::move(EC.get());
      NonDominantNode->ns = Explicit;
    }
    // This covers cases where the incoming dominant node HAS a default
    // namespace definition, but MIGHT NOT NECESSARILY be in that namespace.
    if (xmlNsPtr DominantDefaultDefined =
            getNamespaceWithPrefix(nullptr, DominantNode)) {
      if (OriginalDefinedDefaultHref) {
        if (namespaceOverrides(DominantDefaultDefined->href,
                               OriginalDefinedDefaultHref)) {
          // In this case, the incoming node's default definition overrides
          // the original default definition, all children who relied on that
          // definition must be updated accordingly.
          Expected<xmlNsPtr> EC =
              searchOrDefine(OriginalDefinedDefaultHref, NonDominantNode);
          if (!EC) {
            return EC.takeError();
          }
          xmlNsPtr ExplicitDefault = std::move(EC.get());
          explicateNamespace(ExplicitDefault, NonDominantNode);
        }
      } else {
        // The original did not define a default definition, however the new
        // default definition still applies to all children, so they must be
        // updated to explicitly refer to the namespace they had previously
        // been inheriting implicitly.
        if (xmlNsPtr ClosestDefault = getClosestDefault(NonDominantNode)) {
          Expected<xmlNsPtr> EC =
              searchOrDefine(ClosestDefault->href, NonDominantNode);
          if (!EC) {
            return EC.takeError();
          }
          xmlNsPtr ExplicitDefault = std::move(EC.get());
          explicateNamespace(ExplicitDefault, NonDominantNode);
        }
      }
    }
  }
  if (NewDefinedDefaultHref) {
    xmlNsPtr OriginalNsDef = getNamespaceWithPrefix(nullptr, OriginalNode);
    xmlFree(const_cast<unsigned char *>(OriginalNsDef->href));
    OriginalNsDef->href = NewDefinedDefaultHref;
  }
  xmlFree(const_cast<unsigned char *>(OriginalDefinedDefaultHref));
  return Error::success();
}

static bool isRecognizedNamespace(const unsigned char *NsHref) {
  for (auto &Ns : MtNsHrefsPrefixes) {
    if (xmlStringsEqual(NsHref, TO_XML_CHAR(Ns.first.data()))) {
      return true;
    }
  }
  return false;
}

static bool hasRecognizedNamespace(xmlNodePtr Node) {
  return Node->ns && isRecognizedNamespace(Node->ns->href);
}

// Ensure a node's inherited namespace is actually defined in the tree it
// resides in.
static Error reconcileNamespaces(xmlNodePtr Node) {
  if (!Node) {
    return Error::success();
  }
  if (hasInheritedNs(Node)) {
    Expected<xmlNsPtr> ExplicitOrError = searchOrDefine(Node->ns->href, Node);
    if (!ExplicitOrError) {
      return ExplicitOrError.takeError();
    }
    xmlNsPtr Explicit = std::move(ExplicitOrError.get());
    Node->ns = Explicit;
  }
  for (xmlNodePtr Child = Node->children; Child; Child = Child->next) {
    if (auto E = reconcileNamespaces(Child)) {
      return E;
    }
  }
  return Error::success();
}

static bool isWindowsSettingsNamespace(const unsigned char *NsHref) {
  if (!NsHref)
    return false;
  StringRef Href = FROM_XML_CHAR(NsHref);
  return isRecognizedNamespace(NsHref) && Href.ends_with("/WindowsSettings");
}

static bool elementsIdentical(xmlNodePtr A, xmlNodePtr B) {
  if (A->type != XML_ELEMENT_NODE || B->type != XML_ELEMENT_NODE)
    return false;
  if (!xmlStringsEqual(A->name, B->name))
    return false;
  const unsigned char *HrefA = A->ns ? A->ns->href : nullptr;
  const unsigned char *HrefB = B->ns ? B->ns->href : nullptr;
  if (!xmlStringsEqual(HrefA, HrefB) &&
      !(isWindowsSettingsNamespace(HrefA) && isWindowsSettingsNamespace(HrefB)))
    return false;

  size_t CountA = 0, CountB = 0;
  for (xmlAttrPtr Attr = A->properties; Attr; Attr = Attr->next)
    ++CountA;
  for (xmlAttrPtr Attr = B->properties; Attr; Attr = Attr->next)
    ++CountB;
  if (CountA != CountB)
    return false;
  for (xmlAttrPtr AttrA = A->properties; AttrA; AttrA = AttrA->next) {
    xmlAttrPtr AttrB = getAttribute(B, AttrA->name);
    if (!AttrB)
      return false;
    const unsigned char *AttrHrefA = AttrA->ns ? AttrA->ns->href : nullptr;
    const unsigned char *AttrHrefB = AttrB->ns ? AttrB->ns->href : nullptr;
    if (!xmlStringsEqual(AttrHrefA, AttrHrefB))
      return false;
    const unsigned char *ValA =
        AttrA->children ? AttrA->children->content : nullptr;
    const unsigned char *ValB =
        AttrB->children ? AttrB->children->content : nullptr;
    if (!xmlStringsEqual(ValA, ValB))
      return false;
  }

  xmlNodePtr ChildA = A->children;
  xmlNodePtr ChildB = B->children;
  while (ChildA && ChildB) {
    if (ChildA->type != ChildB->type)
      return false;
    if (ChildA->type == XML_ELEMENT_NODE) {
      if (!elementsIdentical(ChildA, ChildB))
        return false;
    } else if (!xmlStringsEqual(ChildA->content, ChildB->content)) {
      return false;
    }
    ChildA = ChildA->next;
    ChildB = ChildB->next;
  }
  return !ChildA && !ChildB;
}

// Recursively merge the two given manifest trees, depending on which elements
// are of a mergeable type, and choose namespaces according to which have
// higher priority.
static Error treeMerge(xmlNodePtr OriginalRoot, xmlNodePtr AdditionalRoot) {
  if (auto E = mergeAttributes(OriginalRoot, AdditionalRoot))
    return E;
  if (auto E = mergeNamespaces(OriginalRoot, AdditionalRoot))
    return E;
  bool DeduplicateChildren =
      xmlStringsEqual(OriginalRoot->name, TO_XML_CHAR("windowsSettings"));
  xmlNodePtr AdditionalFirstChild = AdditionalRoot->children;
  xmlNode StoreNext;
  for (xmlNodePtr Child = AdditionalFirstChild; Child; Child = Child->next) {
    if (DeduplicateChildren && Child->type == XML_ELEMENT_NODE) {
      bool AlreadyPresent = false;
      for (xmlNodePtr OrigChild = OriginalRoot->children; OrigChild;
           OrigChild = OrigChild->next) {
        if (elementsIdentical(OrigChild, Child)) {
          if (auto E = mergeNamespaces(OrigChild, Child))
            return E;
          AlreadyPresent = true;
          break;
        }
      }
      if (AlreadyPresent)
        continue;
    }
    xmlNodePtr OriginalChildWithName;
    if (!isMergeableElement(Child->name) ||
        !(OriginalChildWithName =
              getChildWithName(OriginalRoot, Child->name)) ||
        !hasRecognizedNamespace(Child)) {
      StoreNext.next = Child->next;
      xmlUnlinkNode(Child);
      if (!xmlAddChild(OriginalRoot, Child)) {
        return make_error<WindowsManifestError>(Twine("could not merge ") +
                                                FROM_XML_CHAR(Child->name));
      }
      if (auto E = reconcileNamespaces(Child)) {
        return E;
      }
      Child = &StoreNext;
    } else if (auto E = treeMerge(OriginalChildWithName, Child)) {
      return E;
    }
  }
  return Error::success();
}

static void stripComments(xmlNodePtr Root) {
  xmlNode StoreNext;
  for (xmlNodePtr Child = Root->children; Child; Child = Child->next) {
    if (!xmlStringsEqual(Child->name, TO_XML_CHAR("comment"))) {
      stripComments(Child);
      continue;
    }
    StoreNext.next = Child->next;
    xmlNodePtr Remove = Child;
    Child = &StoreNext;
    xmlUnlinkNode(Remove);
    xmlFreeNode(Remove);
  }
}

// libxml2 assumes that attributes do not inherit default namespaces, whereas
// the original  mt.exe does make this assumption.  This function reconciles
// this by setting all attributes to have the inherited default namespace.
static void setAttributeNamespaces(xmlNodePtr Node) {
  for (xmlAttrPtr Attribute = Node->properties; Attribute;
       Attribute = Attribute->next) {
    if (!Attribute->ns) {
      Attribute->ns = getClosestDefault(Node);
    }
  }
  for (xmlNodePtr Child = Node->children; Child; Child = Child->next) {
    setAttributeNamespaces(Child);
  }
}

// The merging process may create too many prefix defined namespaces.  This
// function removes all unnecessary ones from the tree.
static void checkAndStripPrefixes(xmlNodePtr Node,
                                  std::vector<xmlNsPtr> &RequiredPrefixes) {
  for (xmlNodePtr Child = Node->children; Child; Child = Child->next) {
    checkAndStripPrefixes(Child, RequiredPrefixes);
  }
  if (Node->ns && Node->ns->prefix != nullptr) {
    xmlNsPtr ClosestDefault = getClosestDefault(Node);
    if (ClosestDefault &&
        xmlStringsEqual(ClosestDefault->href, Node->ns->href)) {
      Node->ns = ClosestDefault;
    } else if (!llvm::is_contained(RequiredPrefixes, Node->ns)) {
      RequiredPrefixes.push_back(Node->ns);
    }
  }
  for (xmlAttrPtr Attribute = Node->properties; Attribute;
       Attribute = Attribute->next) {
    if (Attribute->ns && Attribute->ns->prefix != nullptr) {
      xmlNsPtr ClosestDefault = getClosestDefault(Node);
      if (ClosestDefault &&
          xmlStringsEqual(ClosestDefault->href, Attribute->ns->href)) {
        Attribute->ns = ClosestDefault;
      } else if (!llvm::is_contained(RequiredPrefixes, Node->ns)) {
        RequiredPrefixes.push_back(Attribute->ns);
      }
    }
  }
  xmlNsPtr Prev;
  xmlNs Temp;
  for (xmlNsPtr Def = Node->nsDef; Def; Def = Def->next) {
    if (!Def->prefix || llvm::is_contained(RequiredPrefixes, Def)) {
      Prev = Def;
      continue;
    }
    if (Def == Node->nsDef) {
      Node->nsDef = Def->next;
    } else {
      Prev->next = Def->next;
    }
    Temp.next = Def->next;
    xmlFreeNs(Def);
    Def = &Temp;
  }
}

Error WindowsManifestMerger::WindowsManifestMergerImpl::merge(
    MemoryBufferRef Manifest) {
  if (Merged)
    return make_error<WindowsManifestError>(
        "merge after getMergedManifest is not supported");
  if (Manifest.getBufferSize() == 0)
    return make_error<WindowsManifestError>(
        "attempted to merge empty manifest");
  xmlSetGenericErrorFunc((void *)this,
                         WindowsManifestMergerImpl::errorCallback);
  std::unique_ptr<xmlDoc, XmlDeleter> ManifestXML(xmlReadMemory(
      Manifest.getBufferStart(), Manifest.getBufferSize(), "manifest.xml",
      nullptr, XML_PARSE_NOBLANKS | XML_PARSE_NODICT));
  xmlSetGenericErrorFunc(nullptr, nullptr);
  if (auto E = getParseError())
    return E;
  if (!ManifestXML)
    return make_error<WindowsManifestError>("invalid xml document");
  xmlNodePtr AdditionalRoot = xmlDocGetRootElement(ManifestXML.get());
  if (!AdditionalRoot)
    return make_error<WindowsManifestError>("invalid xml document");
  stripComments(AdditionalRoot);
  setAttributeNamespaces(AdditionalRoot);
  if (CombinedDoc == nullptr) {
    CombinedDoc = ManifestXML.get();
  } else {
    xmlNodePtr CombinedRoot = xmlDocGetRootElement(CombinedDoc);
    if (!xmlStringsEqual(CombinedRoot->name, AdditionalRoot->name) ||
        !isMergeableElement(AdditionalRoot->name) ||
        !hasRecognizedNamespace(AdditionalRoot)) {
      return make_error<WindowsManifestError>("multiple root nodes");
    }
    if (auto E = treeMerge(CombinedRoot, AdditionalRoot)) {
      return E;
    }
  }
  MergedDocs.push_back(std::move(ManifestXML));
  return Error::success();
}

static std::optional<StringRef> getAttrValue(xmlNodePtr Node,
                                             StringRef AttrName) {
  for (xmlAttrPtr Attr = Node->properties; Attr; Attr = Attr->next) {
    if (StringRef(FROM_XML_CHAR(Attr->name)) == AttrName) {
      if (Attr->children && Attr->children->content)
        return StringRef(FROM_XML_CHAR(Attr->children->content));
      return StringRef("");
    }
  }
  return std::nullopt;
}

static std::string getNodeText(xmlNodePtr Node) {
  xmlChar *Raw = xmlNodeGetContent(Node);
  if (!Raw)
    return "";
  std::string Result(FROM_XML_CHAR(Raw));
  xmlFree(Raw);
  return Result;
}

static bool isValidFourPartVersion(StringRef S) {
  SmallVector<StringRef, 4> Parts;
  S.split(Parts, '.');
  if (Parts.size() != 4)
    return false;
  for (StringRef P : Parts) {
    if (P.empty())
      return false;
    for (char C : P)
      if (!isDigit(C))
        return false;
    uint16_t Val = 0;
    if (P.getAsInteger(10, Val))
      return false;
  }
  return true;
}

static bool isValidPublicKeyToken(StringRef S) {
  if (S == "*")
    return true;
  if (S.size() != 16)
    return false;
  return llvm::all_of(S, [](char C) { return isHexDigit(C); });
}

static bool isValidProcessorArchitecture(StringRef S) {
  for (StringRef Valid :
       {"x86", "amd64", "ia64", "arm", "arm64", "msil", "*"}) {
    if (S == Valid)
      return true;
  }
  return false;
}

// Real mt.exe strictly requires 40-char lowercase hex SHA-1 digests.
static bool isLowerHex40(StringRef S) {
  if (S.size() != 40)
    return false;
  return llvm::all_of(
      S, [](char C) { return (C >= '0' && C <= '9') || (C >= 'a' && C <= 'f'); });
}

static std::string resolveFilePath(StringRef SearchDir, StringRef FileName) {
  if (SearchDir.empty() || sys::path::is_absolute(FileName))
    return FileName.str();
  SmallString<256> Path(SearchDir);
  sys::path::append(Path, FileName);
  return std::string(Path);
}

#if defined(LIBXML_C14N_ENABLED)
static void clearDefaultAttrNamespaces(xmlNodePtr Node) {
  if (!Node)
    return;
  for (xmlAttrPtr Attr = Node->properties; Attr; Attr = Attr->next) {
    if (Attr->ns && Attr->ns->prefix == nullptr)
      Attr->ns = nullptr;
  }
  for (xmlNodePtr Child = Node->children; Child; Child = Child->next)
    clearDefaultAttrNamespaces(Child);
}
#endif

Error WindowsManifestMerger::WindowsManifestMergerImpl::updateFileHashes(
    StringRef SearchDir) {
  if (Merged)
    return make_error<WindowsManifestError>(
        "updateFileHashes after getMergedManifest is not supported");
  if (!CombinedDoc)
    return Error::success();
  xmlNodePtr Root = xmlDocGetRootElement(CombinedDoc);
  if (!Root)
    return Error::success();

  for (xmlNodePtr Child = Root->children; Child; Child = Child->next) {
    if (Child->type != XML_ELEMENT_NODE ||
        !xmlStringsEqual(Child->name, TO_XML_CHAR("file")))
      continue;

    auto NameAttr = getAttrValue(Child, "name");
    if (!NameAttr || NameAttr->empty())
      return make_error<WindowsManifestError>(
          "<file> element is missing required 'name' attribute");

    std::string FullPath = resolveFilePath(SearchDir, *NameAttr);
    ErrorOr<std::unique_ptr<MemoryBuffer>> BufOrErr =
        MemoryBuffer::getFile(FullPath);
    if (!BufOrErr)
      return make_error<WindowsManifestError>(
          Twine("Failed to hash file \"") + *NameAttr +
          "\": " + BufOrErr.getError().message());

    std::array<uint8_t, 20> Digest =
        SHA1::hash(arrayRefFromStringRef((*BufOrErr)->getBuffer()));
    std::string HexHash = toHex(Digest, /*LowerCase=*/true);
    std::string B64Hash = encodeBase64(Digest);

    if (xmlAttrPtr OldAlg = getAttribute(Child, TO_XML_CHAR("hashalg")))
      xmlRemoveProp(OldAlg);
    if (xmlAttrPtr OldHash = getAttribute(Child, TO_XML_CHAR("hash")))
      xmlRemoveProp(OldHash);
    xmlSetProp(Child, TO_XML_CHAR("hashalg"), TO_XML_CHAR("SHA1"));
    xmlSetProp(Child, TO_XML_CHAR("hash"), TO_XML_CHAR(HexHash.c_str()));

    // Remove any existing <asmv2:hash> child before adding the updated one.
    xmlNodePtr Sub = Child->children;
    while (Sub) {
      xmlNodePtr Next = Sub->next;
      if (Sub->type == XML_ELEMENT_NODE &&
          xmlStringsEqual(Sub->name, TO_XML_CHAR("hash"))) {
        xmlUnlinkNode(Sub);
        xmlFreeNode(Sub);
      }
      Sub = Next;
    }

    xmlNodePtr HashNode = xmlNewNode(nullptr, TO_XML_CHAR("hash"));
    xmlNsPtr AsmV2Ns =
        xmlNewNs(HashNode, TO_XML_CHAR("urn:schemas-microsoft-com:asm.v2"),
                 TO_XML_CHAR("asmv2"));
    xmlNsPtr DsigNs =
        xmlNewNs(HashNode, TO_XML_CHAR("http://www.w3.org/2000/09/xmldsig#"),
                 TO_XML_CHAR("dsig"));
    xmlSetNs(HashNode, AsmV2Ns);

    xmlNodePtr Transforms =
        xmlNewChild(HashNode, DsigNs, TO_XML_CHAR("Transforms"), nullptr);
    xmlNodePtr Transform =
        xmlNewChild(Transforms, DsigNs, TO_XML_CHAR("Transform"), nullptr);
    xmlNewProp(Transform, TO_XML_CHAR("Algorithm"),
               TO_XML_CHAR("urn:schemas-microsoft-com:HashTransforms.Identity"));
    xmlNodePtr DigestMethod =
        xmlNewChild(HashNode, DsigNs, TO_XML_CHAR("DigestMethod"), nullptr);
    xmlNewProp(DigestMethod, TO_XML_CHAR("Algorithm"),
               TO_XML_CHAR("http://www.w3.org/2000/09/xmldsig#sha1"));
    xmlNewTextChild(HashNode, DsigNs, TO_XML_CHAR("DigestValue"),
                    TO_XML_CHAR(B64Hash.c_str()));
    xmlAddChild(Child, HashNode);
  }
  return Error::success();
}

Error WindowsManifestMerger::WindowsManifestMergerImpl::validateFileHashes(
    StringRef SearchDir) const {
  if (Merged)
    return make_error<WindowsManifestError>(
        "validateFileHashes after getMergedManifest is not supported");
  if (!CombinedDoc)
    return Error::success();
  xmlNodePtr Root = xmlDocGetRootElement(CombinedDoc);
  if (!Root)
    return Error::success();

  for (xmlNodePtr Child = Root->children; Child; Child = Child->next) {
    if (Child->type != XML_ELEMENT_NODE ||
        !xmlStringsEqual(Child->name, TO_XML_CHAR("file")))
      continue;

    auto NameAttr = getAttrValue(Child, "name");
    if (!NameAttr || NameAttr->empty())
      return make_error<WindowsManifestError>(
          "<file> element is missing required 'name' attribute");

    auto HashAlgAttr = getAttrValue(Child, "hashalg");
    if (!HashAlgAttr || HashAlgAttr->empty())
      return make_error<WindowsManifestError>(
          Twine("<file> name=\"") + *NameAttr +
          "\" is missing 'hashalg' attribute");
    if (*HashAlgAttr != "SHA1")
      return make_error<WindowsManifestError>(
          Twine("Unknown Hash Algorithm '") + *HashAlgAttr +
          "' for <file> name=\"" + *NameAttr + "\"");

    auto HashAttr = getAttrValue(Child, "hash");
    if (!HashAttr || HashAttr->empty())
      return make_error<WindowsManifestError>(
          Twine("<file> name=\"") + *NameAttr +
          "\" is missing 'hash' attribute");
    if (!isLowerHex40(*HashAttr))
      return make_error<WindowsManifestError>(
          Twine("invalid SHA1 hash format for <file> name=\"") + *NameAttr +
          "\"");

    std::string FullPath = resolveFilePath(SearchDir, *NameAttr);
    ErrorOr<std::unique_ptr<MemoryBuffer>> BufOrErr =
        MemoryBuffer::getFile(FullPath);
    if (!BufOrErr)
      return make_error<WindowsManifestError>(
          Twine("Failed to read <file> name=\"") + *NameAttr +
          "\": " + BufOrErr.getError().message());

    std::array<uint8_t, 20> Digest =
        SHA1::hash(arrayRefFromStringRef((*BufOrErr)->getBuffer()));
    std::string ExpectedHex = toHex(Digest, /*LowerCase=*/true);
    std::string ExpectedB64 = encodeBase64(Digest);

    if (*HashAttr != ExpectedHex)
      return make_error<WindowsManifestError>(
          Twine("hash mismatch for <file> name=\"") + *NameAttr + "\"");

    for (xmlNodePtr Sub = Child->children; Sub; Sub = Sub->next) {
      if (Sub->type != XML_ELEMENT_NODE ||
          !xmlStringsEqual(Sub->name, TO_XML_CHAR("hash")))
        continue;
      for (xmlNodePtr HChild = Sub->children; HChild; HChild = HChild->next) {
        if (HChild->type != XML_ELEMENT_NODE)
          continue;
        if (xmlStringsEqual(HChild->name, TO_XML_CHAR("DigestMethod"))) {
          if (auto Alg = getAttrValue(HChild, "Algorithm")) {
            if (*Alg != "http://www.w3.org/2000/09/xmldsig#sha1")
              return make_error<WindowsManifestError>(
                  Twine("Unknown Hash Algorithm '") + *Alg +
                  "' in <dsig:DigestMethod> for <file> name=\"" + *NameAttr +
                  "\"");
          }
        } else if (xmlStringsEqual(HChild->name, TO_XML_CHAR("DigestValue"))) {
          std::string Val = StringRef(getNodeText(HChild)).trim().str();
          if (Val != ExpectedB64)
            return make_error<WindowsManifestError>(
                Twine("XMLDSig DigestValue mismatch for <file> name=\"") +
                *NameAttr + "\"");
        }
      }
    }
  }
  return Error::success();
}

static Error validateAssemblyIdentityNode(xmlNodePtr IdNode) {
  auto Name = getAttrValue(IdNode, "name");
  if (!Name || Name->empty())
    return make_error<WindowsManifestError>(
        "<assemblyIdentity> is missing required 'name' attribute");

  if (auto Ver = getAttrValue(IdNode, "version")) {
    if (!isValidFourPartVersion(*Ver))
      return make_error<WindowsManifestError>(
          Twine("invalid <assemblyIdentity> version '") + *Ver + "'");
  }
  if (auto Pkt = getAttrValue(IdNode, "publicKeyToken")) {
    if (!isValidPublicKeyToken(*Pkt))
      return make_error<WindowsManifestError>(
          Twine("invalid <assemblyIdentity> publicKeyToken '") + *Pkt + "'");
  }
  if (auto Arch = getAttrValue(IdNode, "processorArchitecture")) {
    if (!isValidProcessorArchitecture(*Arch))
      return make_error<WindowsManifestError>(
          Twine("invalid <assemblyIdentity> processorArchitecture '") + *Arch +
          "'");
  }
  return Error::success();
}

static Error validateGuidAttr(xmlNodePtr Node, StringRef ElemName,
                              StringRef AttrName, bool Required) {
  auto Val = getAttrValue(Node, AttrName);
  if (!Val) {
    if (Required)
      return make_error<WindowsManifestError>(Twine("<") + ElemName +
                                              "> is missing required '" +
                                              AttrName + "' attribute");
    return Error::success();
  }
  if (!WindowsGUID::isValid(*Val, /*RequireBraces=*/true))
    return make_error<WindowsManifestError>(
        Twine("invalid GUID '") + *Val + "' in <" + ElemName + "> '" +
        AttrName + "' attribute");
  return Error::success();
}

Error WindowsManifestMerger::WindowsManifestMergerImpl::validateManifest()
    const {
  if (Merged)
    return make_error<WindowsManifestError>(
        "validateManifest after getMergedManifest is not supported");
  if (!CombinedDoc)
    return make_error<WindowsManifestError>("manifest document is empty");
  xmlNodePtr Root = xmlDocGetRootElement(CombinedDoc);
  if (!Root || !xmlStringsEqual(Root->name, TO_XML_CHAR("assembly")))
    return make_error<WindowsManifestError>(
        "root element must be <assembly>");
  if (!Root->ns ||
      !xmlStringsEqual(Root->ns->href,
                       TO_XML_CHAR("urn:schemas-microsoft-com:asm.v1")))
    return make_error<WindowsManifestError>(
        "root <assembly> must be in namespace 'urn:schemas-microsoft-com:asm.v1'");

  if (auto MVer = getAttrValue(Root, "manifestVersion")) {
    if (*MVer != "1.0")
      return make_error<WindowsManifestError>(
          Twine("invalid manifestVersion '") + *MVer + "' (expected '1.0')");
  }

  bool HasDefIdentity = false;
  for (xmlNodePtr Child = Root->children; Child; Child = Child->next) {
    if (Child->type != XML_ELEMENT_NODE)
      continue;
    StringRef Name = FROM_XML_CHAR(Child->name);
    if (Name == "assemblyIdentity") {
      HasDefIdentity = true;
      if (Error E = validateAssemblyIdentityNode(Child))
        return E;
    } else if (Name == "dependency") {
      for (xmlNodePtr Dep = Child->children; Dep; Dep = Dep->next) {
        if (Dep->type != XML_ELEMENT_NODE ||
            !xmlStringsEqual(Dep->name, TO_XML_CHAR("dependentAssembly")))
          continue;
        for (xmlNodePtr Sub = Dep->children; Sub; Sub = Sub->next) {
          if (Sub->type == XML_ELEMENT_NODE &&
              xmlStringsEqual(Sub->name, TO_XML_CHAR("assemblyIdentity"))) {
            if (Error E = validateAssemblyIdentityNode(Sub))
              return E;
          }
        }
      }
    } else if (Name == "file") {
      for (xmlNodePtr Sub = Child->children; Sub; Sub = Sub->next) {
        if (Sub->type != XML_ELEMENT_NODE)
          continue;
        StringRef SubName = FROM_XML_CHAR(Sub->name);
        if (SubName == "comClass") {
          if (Error E = validateGuidAttr(Sub, "comClass", "clsid", true))
            return E;
          if (Error E = validateGuidAttr(Sub, "comClass", "tlbid", false))
            return E;
        } else if (SubName == "typelib") {
          if (Error E = validateGuidAttr(Sub, "typelib", "tlbid", true))
            return E;
        } else if (SubName == "comInterfaceProxyStub") {
          if (Error E =
                  validateGuidAttr(Sub, "comInterfaceProxyStub", "iid", true))
            return E;
          if (Error E = validateGuidAttr(Sub, "comInterfaceProxyStub", "tlbid",
                                         false))
            return E;
          if (Error E = validateGuidAttr(Sub, "comInterfaceProxyStub",
                                         "proxyStubClsid32", false))
            return E;
          if (Error E = validateGuidAttr(Sub, "comInterfaceProxyStub",
                                         "baseInterface", false))
            return E;
        }
      }
    } else if (Name == "comInterfaceExternalProxyStub") {
      if (Error E = validateGuidAttr(Child, "comInterfaceExternalProxyStub",
                                     "iid", true))
        return E;
      if (Error E = validateGuidAttr(Child, "comInterfaceExternalProxyStub",
                                     "tlbid", false))
        return E;
      if (Error E = validateGuidAttr(Child, "comInterfaceExternalProxyStub",
                                     "proxyStubClsid32", false))
        return E;
      if (Error E = validateGuidAttr(Child, "comInterfaceExternalProxyStub",
                                     "baseInterface", false))
        return E;
    } else if (Name == "clrClass" || Name == "clrSurrogate") {
      if (Error E = validateGuidAttr(Child, Name, "clsid", true))
        return E;
    }
  }

  if (!HasDefIdentity)
    return make_error<WindowsManifestError>(
        "manifest is missing required <assemblyIdentity> element");

  return Error::success();
}

Error WindowsManifestMerger::WindowsManifestMergerImpl::checkForDuplicates()
    const {
  if (Merged)
    return make_error<WindowsManifestError>(
        "checkForDuplicates after getMergedManifest is not supported");
  if (!CombinedDoc)
    return Error::success();
  xmlNodePtr Root = xmlDocGetRootElement(CombinedDoc);
  if (!Root)
    return Error::success();

  unsigned IdentityCount = 0;
  StringSet<> SeenFiles;
  StringSet<> SeenExtProxyStubs;
  StringSet<> SeenClrClsids;
  StringSet<> SeenDeps;

  for (xmlNodePtr Child = Root->children; Child; Child = Child->next) {
    if (Child->type != XML_ELEMENT_NODE)
      continue;
    StringRef Name = FROM_XML_CHAR(Child->name);
    if (Name == "assemblyIdentity") {
      if (++IdentityCount > 1)
        return make_error<WindowsManifestError>(
            "manifest contains duplicate <assemblyIdentity> elements");
    } else if (Name == "file") {
      if (auto FileName = getAttrValue(Child, "name")) {
        if (!SeenFiles.insert(FileName->lower()).second)
          return make_error<WindowsManifestError>(
              Twine("manifest contains duplicate <file> elements for '") +
              *FileName + "'");
      }

      // Scoped per <file>: real mt.exe permits the same CLSID across distinct
      // <file> elements while rejecting duplicates within the same <file>.
      StringSet<> SeenComClsids;
      StringSet<> SeenTypelibs;
      StringSet<> SeenProxyStubs;
      StringSet<> SeenWindowClasses;
      for (xmlNodePtr Sub = Child->children; Sub; Sub = Sub->next) {
        if (Sub->type != XML_ELEMENT_NODE)
          continue;
        StringRef SubName = FROM_XML_CHAR(Sub->name);
        if (SubName == "comClass") {
          if (auto Clsid = getAttrValue(Sub, "clsid")) {
            if (!SeenComClsids.insert(Clsid->lower()).second)
              return make_error<WindowsManifestError>(
                  Twine("manifest contains duplicate <comClass> elements for '") +
                  *Clsid + "'");
          }
        } else if (SubName == "typelib") {
          if (auto Tlbid = getAttrValue(Sub, "tlbid")) {
            if (!SeenTypelibs.insert(Tlbid->lower()).second)
              return make_error<WindowsManifestError>(
                  Twine("manifest contains duplicate <typelib> elements for '") +
                  *Tlbid + "'");
          }
        } else if (SubName == "comInterfaceProxyStub") {
          if (auto Iid = getAttrValue(Sub, "iid")) {
            if (!SeenProxyStubs.insert(Iid->lower()).second)
              return make_error<WindowsManifestError>(
                  Twine("manifest contains duplicate <comInterfaceProxyStub> "
                        "elements for '") +
                  *Iid + "'");
          }
        } else if (SubName == "windowClass") {
          std::string Wnd = StringRef(getNodeText(Sub)).trim().lower();
          if (!Wnd.empty() && !SeenWindowClasses.insert(Wnd).second)
            return make_error<WindowsManifestError>(
                Twine("manifest contains duplicate <windowClass> elements for "
                      "'") +
                Wnd + "'");
        }
      }
    } else if (Name == "comInterfaceExternalProxyStub") {
      if (auto Iid = getAttrValue(Child, "iid")) {
        if (!SeenExtProxyStubs.insert(Iid->lower()).second)
          return make_error<WindowsManifestError>(
              Twine("manifest contains duplicate "
                    "<comInterfaceExternalProxyStub> elements for '") +
              *Iid + "'");
      }
    } else if (Name == "clrClass" || Name == "clrSurrogate") {
      if (auto Clsid = getAttrValue(Child, "clsid")) {
        if (!SeenClrClsids.insert(Clsid->lower()).second)
          return make_error<WindowsManifestError>(
              Twine("manifest contains duplicate <") + Name +
              "> elements for '" + *Clsid + "'");
      }
    } else if (Name == "dependency") {
      for (xmlNodePtr Dep = Child->children; Dep; Dep = Dep->next) {
        if (Dep->type != XML_ELEMENT_NODE ||
            !xmlStringsEqual(Dep->name, TO_XML_CHAR("dependentAssembly")))
          continue;
        for (xmlNodePtr Sub = Dep->children; Sub; Sub = Sub->next) {
          if (Sub->type != XML_ELEMENT_NODE ||
              !xmlStringsEqual(Sub->name, TO_XML_CHAR("assemblyIdentity")))
            continue;
          auto GetLower = [&](StringRef Attr) -> std::string {
            auto V = getAttrValue(Sub, Attr);
            return V ? V->lower() : "";
          };
          std::string Lang = GetLower("language");
          if (Lang.empty())
            Lang = GetLower("culture");
          std::string Key = GetLower("name") + "|" + GetLower("version") + "|" +
                            GetLower("processorArchitecture") + "|" +
                            GetLower("publicKeyToken") + "|" + Lang;
          if (!SeenDeps.insert(Key).second)
            return make_error<WindowsManifestError>(
                Twine("manifest contains duplicate <dependency> elements for '") +
                GetLower("name") + "'");
        }
      }
    }
  }
  return Error::success();
}

Expected<std::unique_ptr<MemoryBuffer>>
WindowsManifestMerger::WindowsManifestMergerImpl::getMergedManifest(
    bool Canonicalize) {
  if (!Merged) {
    Merged = true;

    if (!CombinedDoc)
      return nullptr;

    xmlNodePtr CombinedRoot = xmlDocGetRootElement(CombinedDoc);
    if (!Canonicalize || MergedDocs.size() > 1) {
      std::vector<xmlNsPtr> RequiredPrefixes;
      checkAndStripPrefixes(CombinedRoot, RequiredPrefixes);
    }

    std::unique_ptr<xmlDoc, XmlDeleter> OutputDoc(
        xmlNewDoc((const unsigned char *)"1.0"));
    xmlDocSetRootElement(OutputDoc.get(), CombinedRoot);
    assert(nullptr == xmlDocGetRootElement(CombinedDoc));

    if (Canonicalize) {
#if defined(LIBXML_C14N_ENABLED)
      clearDefaultAttrNamespaces(CombinedRoot);
      xmlChar *C14NBuf = nullptr;
      int C14NLen = xmlC14NDocDumpMemory(OutputDoc.get(), nullptr, XML_C14N_1_0,
                                         nullptr, /*with_comments=*/0, &C14NBuf);
      if (C14NLen < 0 || !C14NBuf) {
        if (C14NBuf)
          xmlFree(C14NBuf);
        return make_error<WindowsManifestError>(
            "XML C14N canonicalization failed");
      }
      CanonicalBuffer = "<?xml version=\"1.0\" encoding=\"UTF-8\" "
                        "standalone=\"yes\"?>\n";
      CanonicalBuffer.append(FROM_XML_CHAR(C14NBuf),
                             static_cast<size_t>(C14NLen));
      xmlFree(C14NBuf);
      return MemoryBuffer::getMemBufferCopy(CanonicalBuffer);
#else
      return make_error<WindowsManifestError>(
          "XML C14N canonicalization is not enabled in this libxml2 build");
#endif
    }

    xmlChar *Buff = nullptr;
    xmlDocDumpFormatMemoryEnc(OutputDoc.get(), &Buff, &BufferSize, "UTF-8", 1);
    Buffer.reset(Buff);
  }

  if (!CanonicalBuffer.empty())
    return MemoryBuffer::getMemBufferCopy(CanonicalBuffer);
  return BufferSize ? MemoryBuffer::getMemBufferCopy(StringRef(
                          FROM_XML_CHAR(Buffer.get()), (size_t)BufferSize))
                    : nullptr;
}

static void replacementsErrorCallback(void *Ctx, const char *, ...) {
  *static_cast<bool *>(Ctx) = true;
}

Expected<std::vector<std::pair<std::string, std::string>>>
windows_manifest::parseReplacementsXML(MemoryBufferRef XML) {
  if (XML.getBufferSize() == 0)
    return make_error<WindowsManifestError>(
        "Windows was unable to parse the requested XML data");

  bool HadError = false;
  xmlSetGenericErrorFunc(&HadError, replacementsErrorCallback);
  xmlDocPtr Doc = xmlReadMemory(XML.getBufferStart(), XML.getBufferSize(),
                                "replacements.xml", nullptr,
                                XML_PARSE_NOBLANKS | XML_PARSE_NODICT);
  xmlSetGenericErrorFunc(nullptr, nullptr);
  if (HadError || !Doc) {
    if (Doc)
      xmlFreeDoc(Doc);
    return make_error<WindowsManifestError>(
        "Windows was unable to parse the requested XML data");
  }

  std::vector<std::pair<std::string, std::string>> Result;
  xmlNodePtr Root = xmlDocGetRootElement(Doc);
  if (Root) {
    for (xmlNodePtr Child = Root->children; Child; Child = Child->next) {
      if (Child->type != XML_ELEMENT_NODE)
        continue;
      if (StringRef(FROM_XML_CHAR(Child->name)) != "Replacement")
        continue;
      auto Name = getAttrValue(Child, "Name");
      auto Value = getAttrValue(Child, "Value");
      if (Name && !Name->empty() && Value)
        Result.emplace_back(Name->str(), Value->str());
    }
  }
  xmlFreeDoc(Doc);
  return Result;
}

bool windows_manifest::isAvailable() { return true; }

#else

Error WindowsManifestMerger::WindowsManifestMergerImpl::merge(
    MemoryBufferRef Manifest) {
  return make_error<WindowsManifestError>("no libxml2");
}

Expected<std::unique_ptr<MemoryBuffer>>
WindowsManifestMerger::WindowsManifestMergerImpl::getMergedManifest(
    bool Canonicalize) {
  if (Canonicalize)
    return make_error<WindowsManifestError>("no libxml2");
  return nullptr;
}

Error WindowsManifestMerger::WindowsManifestMergerImpl::updateFileHashes(
    StringRef SearchDir) {
  (void)SearchDir;
  return make_error<WindowsManifestError>("no libxml2");
}

Error WindowsManifestMerger::WindowsManifestMergerImpl::validateFileHashes(
    StringRef SearchDir) const {
  (void)SearchDir;
  return make_error<WindowsManifestError>("no libxml2");
}

Error WindowsManifestMerger::WindowsManifestMergerImpl::validateManifest()
    const {
  return make_error<WindowsManifestError>("no libxml2");
}

Error WindowsManifestMerger::WindowsManifestMergerImpl::checkForDuplicates()
    const {
  return make_error<WindowsManifestError>("no libxml2");
}

Expected<std::vector<std::pair<std::string, std::string>>>
windows_manifest::parseReplacementsXML(MemoryBufferRef XML) {
  (void)XML;
  return make_error<WindowsManifestError>("no libxml2");
}

bool windows_manifest::isAvailable() { return false; }

#endif

WindowsManifestMerger::WindowsManifestMerger()
    : Impl(std::make_unique<WindowsManifestMergerImpl>()) {}

WindowsManifestMerger::~WindowsManifestMerger() = default;

Error WindowsManifestMerger::merge(MemoryBufferRef Manifest) {
  return Impl->merge(Manifest);
}

std::unique_ptr<MemoryBuffer> WindowsManifestMerger::getMergedManifest() {
  auto BufOrErr = Impl->getMergedManifest(/*Canonicalize=*/false);
  if (!BufOrErr) {
    consumeError(BufOrErr.takeError());
    return nullptr;
  }
  return std::move(*BufOrErr);
}

std::unique_ptr<MemoryBuffer>
WindowsManifestMerger::getMergedManifest(bool Canonicalize) {
  auto BufOrErr = Impl->getMergedManifest(Canonicalize);
  if (!BufOrErr) {
    consumeError(BufOrErr.takeError());
    return nullptr;
  }
  return std::move(*BufOrErr);
}

Expected<std::unique_ptr<MemoryBuffer>>
WindowsManifestMerger::getMergedManifestCanonicalized() {
  return Impl->getMergedManifest(/*Canonicalize=*/true);
}

Error WindowsManifestMerger::updateFileHashes(StringRef SearchDir) {
  return Impl->updateFileHashes(SearchDir);
}

Error WindowsManifestMerger::validateFileHashes(StringRef SearchDir) const {
  return Impl->validateFileHashes(SearchDir);
}

Error WindowsManifestMerger::validateManifest() const {
  return Impl->validateManifest();
}

Error WindowsManifestMerger::checkForDuplicates() const {
  return Impl->checkForDuplicates();
}

void WindowsManifestMerger::WindowsManifestMergerImpl::errorCallback(
    void *Ctx, const char *Format, ...) {
  auto *Merger = (WindowsManifestMergerImpl *)Ctx;
  Merger->ParseErrorOccurred = true;
}

Error WindowsManifestMerger::WindowsManifestMergerImpl::getParseError() {
  if (!ParseErrorOccurred)
    return Error::success();
  return make_error<WindowsManifestError>("invalid xml document");
}
