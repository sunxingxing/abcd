// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_DYNAMIC_ASYNC_H_
#define ABCD_SOURCE_DYNAMIC_ASYNC_H_

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "abcd/source/record_module_context.h"
#include "function_context.h"
#include "function_family.h"

namespace abcd::source {
class DynamicAsync {
 public:
  static std::shared_ptr<const DynamicAsync> Read(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const FunctionContext&, const RecordModuleContext&, ModuleOwnerId);
  static std::shared_ptr<const DynamicAsync> ReadMethod(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const FunctionContext&, const RecordModuleContext&, ModuleOwnerId,
      const abc::MethodLookup&, const analysis::MethodRoleIndex&,
      const analysis::FunctionCreationSites&, ClassCreator = {});
  std::optional<FamilyMember> BuildRoot(
      const FunctionContext&, FunctionOwnerId,
      std::shared_ptr<const DynamicAsync>) const;
  std::span<const std::u16string> FreeNames() const;
  const RouteInputIdentity& Identity() const;
  abc::EntityOffset Method() const;
  abc::EntityOffset Record() const;
  const abc::MethodBody& Body() const;
  bool MatchesOwner(const FunctionContext&) const;
  bool Covers(const FunctionTree&) const;
  analysis::IrRevision Revision() const;
  analysis::CfgRevision Cfg() const;
  std::optional<FamilyMember> BuildMember(
      const FunctionContext&, FunctionOwnerId, const CaptureCells&,
      std::shared_ptr<const DynamicAsync>) const;
  std::optional<std::string> Render(const FunctionTree&,
                                    std::span<const std::string>,
                                    std::string_view constructor = {}) const;

 private:
  struct Data;
  std::optional<FamilyMember> Build(const FunctionContext&, FunctionOwnerId,
                                    std::shared_ptr<const DynamicAsync>,
                                    const CaptureCells*) const;
  explicit DynamicAsync(std::shared_ptr<const Data> data)
      : data_(std::move(data)) {}
  std::shared_ptr<const Data> data_;
};
}  // namespace abcd::source
#endif
