// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_NAMES_H_
#define ABCD_SOURCE_CLASS_NAMES_H_
#include "class_tree.h"
#include "concurrent_references.h"
#include "tree_structure.h"
#include "source_variables.h"
#include <map>
#include <span>
#include <string_view>
namespace abcd::source {
inline constexpr std::string_view kSendableStorageNamespace = "ArkStorage";
inline constexpr std::string_view kSendableReferenceName = "ESObject";
inline constexpr std::string_view kDiscardedPatternElement = "discardedElement";
inline constexpr std::string_view kPrivateGenerator = "generator";
inline constexpr std::string_view kObjectRestKeySelector = "selectRestKey";
inline constexpr std::string_view kBranchMatch = "matched";
inline constexpr std::string_view kGuardedCallActivation = "didCall";
struct ClassNames {
  // Borrow the exact name entry, never a property or metadata spelling that
  // happens to have equal text. The plan lives only as long as its trees.
  struct Rename {
    const std::u16string* original;
    std::size_t replacement;
    bool function_declaration = false;
  };
  std::vector<Rename> renames;
  std::vector<std::u16string> replacements;
  [[nodiscard]] std::u16string_view BindingName(const std::u16string&) const;
  [[nodiscard]] std::optional<std::u16string_view> DeclarationName(const std::u16string&) const;
  // A named function expression introduces an immutable lexical self binding.
  // Only allow it after checking free references throughout the subtree.
  std::vector<const FunctionTree*> named_functions;
  [[nodiscard]] bool CanNameFunction(const FunctionTree& tree) const;
  struct Entry { const ClassTree* definition; bool named; };
  struct Use { bool named; };
  std::vector<Entry> entries;
  // The native inner name belongs to this exact constructor, not to a
  // mutable outer alias that happened to receive the class expression.
  std::map<const FunctionTree*, std::u16string_view> constructor_names;
  // Verified instance definitions belonging to this exact constructor.
  std::map<const FunctionTree*, const FunctionTree*> instance_definitions;
  // Owned descendant plans used for this exact immutable printing projection.
  // Sorted by tree identity; supplied caller plans remain borrowed by caller.
  std::vector<SourceVariables> prepared;
  // Ordinary module aliases outside every potentially shadowing output scope.
  // Sorted by request for the enclosing concurrent reference proof.
  std::vector<ConcurrentImportAlias> concurrent_imports;
  // One erased type namespace in the record's module prologue. Descendant
  // printers borrow this plan and share the same binding.
  std::optional<std::size_t> sendable_storage_namespace;
  // The unqualified type alias preserves TYPE_REF when ESObject is shadowed.
  std::optional<std::size_t> sendable_reference_alias;
  bool sendable_reference_types = false;
  // A verified constructor spread in any emitted body fixes the compiler
  // dialect for generated names and their TDZ checks throughout the family.
  bool ark_construct_spread = false;
  // Reserved family-wide stem. Its decimal group followed by an underscore
  // cannot begin an existing name in any enclosing or descendant scope.
  std::optional<std::size_t> discarded_pattern_group;
  std::optional<std::size_t> private_generator_group;
  std::optional<std::size_t> object_rest_key_selector;
  std::optional<std::size_t> guarded_call_activation;
  std::optional<std::size_t> branch_match;
  // Naming also depends on the caller's immutable external binding context.
  const GlobalScope* scope=nullptr;
  [[nodiscard]] Use Lookup(const ClassTree&) const;
  struct Variables {const SourceVariables* plan;};
  [[nodiscard]] Variables Lookup(const FunctionTree&) const;
};
// Plan added class-self scopes over unchanged, checked source ownership. Native
// naming is safe only if no actual reference would resolve to the added name.
// Walk lexical class scopes, captures and heritage once; never test a spelling
// against every body independently. Missing bodies remain explicit unknowns.
[[nodiscard]] std::variant<ClassNames, TreeStructureError> PlanClassNames(
    const ConstructedFamily&, const GlobalScope*);
[[nodiscard]] std::variant<ClassNames, TreeStructureError> PlanClassNames(
    const FunctionTree&, const GlobalScope*);
[[nodiscard]] std::variant<ClassNames, TreeStructureError> PlanClassNames(
    const ClassTree&, const GlobalScope*);
// Printing changes expression ownership through proven snapshot/store
// projections. Analyze those destinations before introducing class-self scopes.
// Canonical overloads above remain available for lexical ownership analysis.
// Supplied plans belong to these exact unchanged tree objects and outlive this
// call. They are borrowed without charging or recomputing caller-owned facts.
[[nodiscard]] std::variant<ClassNames, TreeStructureError> PlanPrintedClassNames(
    const ConstructedFamily&, const GlobalScope*,
    std::span<const SourceVariables> = {});
[[nodiscard]] std::variant<ClassNames, TreeStructureError> PlanPrintedClassNames(
    const FunctionTree&, const GlobalScope*, std::span<const SourceVariables> = {});
[[nodiscard]] std::variant<ClassNames, TreeStructureError> PlanPrintedClassNames(
    const ClassTree&, const GlobalScope*, std::span<const SourceVariables> = {});
}
#endif
