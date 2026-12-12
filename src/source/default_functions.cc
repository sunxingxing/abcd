// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "default_functions.h"
#include "tree_checks.h"

#include <algorithm>
#include <new>
#include <stdexcept>

namespace abcd::source {
namespace {
using Error = DefaultSignatureError;
void Require(bool ok) { if (!ok) throw Error::kPlacement; }
Error Resource(TreeStructureError error) {
  return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
}
// The sealed owner validates original/residual correspondence. Sorting only its
// creation IDs avoids assuming parameter order is operation-storage order.
std::vector<const SignatureCreation*> Index(const DefaultBody& body) {
  if (!body.SignatureCreations().empty()) {
    const auto source = body.VerifyCellParameterSource();
    if (const auto* error = std::get_if<CellParameterDefaultFailure>(&source)) {
      if (error->kind == CellParameterDefaultError::kWorkLimit) throw Error::kWorkLimit;
      if (error->kind == CellParameterDefaultError::kResourceLimit) throw Error::kResourceLimit;
      throw Error::kContext;
    }
    const auto cost = std::get<CellParameterDefaultCost>(source);
  }
  std::vector<const SignatureCreation*> result;
  result.resize(body.SignatureCreations().size());
  for (std::size_t i = 0; i < result.size(); ++i) {
    result[i] = &body.SignatureCreations()[i];
  }
  std::sort(result.begin(), result.end(), [&](auto a, auto b) {
    return a->creation < b->creation;
  });
  for (std::size_t i = 1; i < result.size(); ++i) {
    Require(result[i - 1]->creation < result[i]->creation);
  }
  return result;
}
// A merge walk proves exact ownership, including absent and duplicate signature
// occurrences. A removed residual operation cannot silently become a body child.
template<class Emit>
void Walk(const DefaultBody& owner, std::span<const FunctionBinding> bindings,
          std::span<const SignatureCreation* const> signature, Emit emit) {
  std::size_t next = 0;
  const auto& graph = owner.Graph();
  for (std::size_t i = 0; i < bindings.size(); ++i) {
    const auto& binding = bindings[i];
    Require(!i || bindings[i - 1].Key() < binding.Key());
    Require(binding.creation.value < graph.ops.size());
    Require(next == signature.size() || binding.creation <= signature[next]->creation);
    const SignatureCreation* entry = nullptr;
    if (next < signature.size() && binding.creation == signature[next]->creation) {
      Require(binding.property == analysis::kNoLiteralProperty);
      entry = signature[next++];
    } else Require(graph.ops[binding.creation.value].life == analysis::ValueLife::kLive);
    emit(binding, entry);
  }
  Require(next == signature.size());
}
void Copy(const FunctionBinding& source, FunctionBinding& target) {
  target.creation = source.creation; target.child = source.child; target.property = source.property;
  target.captures.resize(source.captures.size());
  std::copy(source.captures.begin(), source.captures.end(), target.captures.begin());
}
void Equal(const FunctionBinding& source, const FunctionBinding& target) {
  Require(source.Key() == target.Key() && source.child == target.child && source.captures.size() == target.captures.size());
  for (std::size_t i = 0; i < source.captures.size(); ++i) {
    Require(source.captures[i] == target.captures[i]);
  }
}
}  // namespace
std::vector<const SignatureFunctionBinding*> IndexSignatureFunctions(
    const DefaultBody& owner, std::span<const SignatureFunctionBinding> functions,
    std::size_t formal_count) {
  Require(functions.size() == owner.SignatureCreations().size());
  std::vector<const SignatureFunctionBinding*> result;
  if (functions.empty()) return result;
  result.resize(formal_count);
  for (std::size_t i = 0; i < functions.size(); ++i) {
    const auto& function = functions[i];
    Require(function.parameter.value < result.size() && !result[function.parameter.value]);
    Require(function.binding.property == analysis::kNoLiteralProperty &&
            (!i || functions[i - 1].binding.Key() < function.binding.Key()));
    result[function.parameter.value] = &function;
  }
  for (const auto& creation : owner.SignatureCreations()) {
    Require(creation.parameter < result.size());
    const auto* function = result[creation.parameter];
    Require(function && function->binding.creation == creation.creation);
  }
  return result;
}
std::variant<DefaultFunctions, DefaultSignatureError> PartitionDefaultFunctions(
    const DefaultBody& owner, std::span<const FunctionBinding> bindings) {
  try {
    const auto signature = Index(owner);
    Require(signature.size() <= bindings.size());
    DefaultFunctions result;
    result.body.resize(bindings.size() - signature.size());
    result.signature.resize(signature.size());
    std::size_t body = 0, entry = 0;
    Walk(owner, bindings, signature, [&](const auto& binding, const SignatureCreation* creation) {
      if (creation) {
        Require(entry < result.signature.size());
        auto& target = result.signature[entry++]; target.parameter = {creation->parameter};
        Copy(binding, target.binding);
      } else {
        Require(body < result.body.size()); Copy(binding, result.body[body++]);
      }
    });
    Require(body == result.body.size() && entry == result.signature.size());
    return result;
  } catch (Error error) { return error;
  } catch (TreeStructureError error) { return Resource(error);
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<std::uint64_t, DefaultSignatureError> VerifyDefaultFunctions(
    const DefaultBody& owner, std::span<const FunctionBinding> bindings,
    const DefaultFunctions& result) {
  try {
    const auto signature = Index(owner);
    Require(signature.size() <= bindings.size() && result.signature.size() == signature.size() &&
            result.body.size() == bindings.size() - signature.size());
    std::size_t body = 0, entry = 0;
    Walk(owner, bindings, signature, [&](const auto& binding, const SignatureCreation* creation) {
      if (creation) {
        Require(entry < result.signature.size()); const auto& target = result.signature[entry++];
        Require(target.parameter.value == creation->parameter); Equal(binding, target.binding);
      } else {
        Require(body < result.body.size()); Equal(binding, result.body[body++]);
      }
    });
    Require(body == result.body.size() && entry == result.signature.size());
    return std::uint64_t{};
  } catch (Error error) { return error;
  } catch (TreeStructureError error) { return Resource(error);
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
