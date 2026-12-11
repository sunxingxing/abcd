// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_INITIALIZER_FILE_H_
#define ABCD_SOURCE_CLASS_INITIALIZER_FILE_H_
#include "function_file.h"
#include "function_context.h"
#include "class_creator.h"
namespace abcd::source {
struct SendableModuleSlots;
struct SendableClassStore;
struct ClassInitializerFunction {
  FunctionContext context;
  FileFunction function;
  std::uint64_t verification_work = 0;
  std::uint64_t Work() const { return context.Work() + verification_work; }
};
struct ClassPrivateFieldScope {
  const EnvironmentCleanup* proof;
  const analysis::PrivateNameWindow* window;
  abc::EntityOffset creator;
  abc::CodeOffset creation;
  analysis::CapturedDepth depth;
};
struct ClassPrivateFieldSites {
  std::vector<analysis::PrivateFieldSite> sites;
  std::uint64_t work = 0;
  std::optional<ClassPrivateFieldScope> scope{};
};
// Bind the exact class occurrence to the already indexed template accesses.
// Ordinary and phased body readers still check their own original instructions.
[[nodiscard]] std::variant<ClassPrivateFieldSites, ClassInitializerError> ReadClassPrivateFieldSites(
    const FileFunction&, const FunctionContext&, const ClassPrivateInstallation&,
    analysis::SemanticBudget = {});
// Scope is rebased along this actual family creation's ordinary capture
// chain. Same template bodies at different creation sites stay distinct.
[[nodiscard]] std::variant<ClassPrivateFieldSites, ClassInitializerError> ReadCapturedPrivateFieldSites(
    const ClassPrivateFieldScope&, abc::MethodPosition, analysis::SemanticBudget = {});
using ClassInitializerReadFailure = std::variant<ClassInitializerError, CreationContextFailure,
    FunctionFileFailure, abc::MetadataError>;
// Indexed creation sites belong to the original file. Projections can change
// the working PC, but must preserve the original occurrence and its operands.
[[nodiscard]] bool MatchesInitializerCreation(const analysis::ValueProgram&, analysis::OpId,
    abc::EntityOffset creator, const analysis::FunctionCreationSite*);
// Resolve the genuine occurrence without loading a body. Conditional family
// evidence can use it without weakening or retrying the Closed reader below.
[[nodiscard]] std::variant<FunctionContext, ClassInitializerReadFailure> ResolveClassInitializerContext(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const analysis::MethodRoleIndex&,
    const analysis::FunctionCreationSites&, const ClassCreator&, const ClassInitializerCall&,
    analysis::SemanticBudget = {}, const SendableClassStore* = nullptr,
    const SendableModuleSlots* = nullptr);
[[nodiscard]] std::variant<FunctionContext, ClassInitializerReadFailure> ResolveClassInstanceInitializerContext(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const analysis::MethodRoleIndex&,
    const analysis::FunctionCreationSites&, const FileFunction&, const ClassInstanceInitializer&,
    analysis::SemanticBudget = {}, const ClassPrivateInstallation* = nullptr);
// Fresh unchanged parent (normal or phased creator) and same-file indexes. Bind the indexed call to the
// actual DEFINEMETHOD occurrence, then read its body through FunctionInput and
// FunctionValues with initialized dynamic this. No statement/body substitution.
// Own-field lowering and safe placement into class syntax are still required.
[[nodiscard]] std::variant<ClassInitializerFunction, ClassInitializerReadFailure> ReadClassInitializerFunction(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const analysis::MethodRoleIndex&,
    const analysis::FunctionCreationSites&, const ClassCreator&, const ClassInitializerCall&,
    analysis::SemanticBudget = {}, const RecordModuleContext* modules = nullptr,
    InputCaptureMode mode = InputCaptureMode::kClosed,
    const ClassPrivateInstallation* private_class = nullptr);
// Stored instance initializer occurrence (class creation, prototype home,
// single slot store): the same genuine DEFINEMETHOD binding and Closed body
// read as above. Field placement and the constructor event are separate.
[[nodiscard]] std::variant<ClassInitializerFunction, ClassInitializerReadFailure> ReadClassInstanceInitializer(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const analysis::MethodRoleIndex&,
    const analysis::FunctionCreationSites&, const FileFunction&, const ClassInstanceInitializer&,
    analysis::SemanticBudget = {}, const RecordModuleContext* modules = nullptr,
    InputCaptureMode mode = InputCaptureMode::kClosed,
    const ClassPrivateInstallation* private_class = nullptr);
}
#endif
