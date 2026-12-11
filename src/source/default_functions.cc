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
std::vector<const SignatureCreation*> Index(const DefaultBody& body, TreeCheckBudget& budget) {
  if (!body.SignatureCreations().empty()) {
    const auto source = body.VerifyCellParameterSource(budget.Remaining());
    if (const auto* error = std::get_if<CellParameterDefaultFailure>(&source)) {
      if (error->kind == CellParameterDefaultError::kWorkLimit) throw Error::kWorkLimit;
      if (error->kind == CellParameterDefaultError::kResourceLimit) throw Error::kResourceLimit;
      throw Error::kContext;
    }
    const auto cost = std::get<CellParameterDefaultCost>(source);
    budget.Admit(cost.allocated_bytes, 1); budget.Step(cost.work);
  }
  std::vector<const SignatureCreation*> result;
  budget.Array(result, body.SignatureCreations().size());
  for (std::size_t i = 0; i < result.size(); ++i) {
    budget.Step(); result[i] = &body.SignatureCreations()[i];
  }
  std::sort(result.begin(), result.end(), [&](auto a, auto b) {
    budget.Step(); return a->creation < b->creation;
  });
  for (std::size_t i = 1; i < result.size(); ++i) {
    budget.Step(); Require(result[i - 1]->creation < result[i]->creation);
  }
  return result;
}
// A merge walk proves exact ownership, including absent and duplicate signature
// occurrences. A removed residual operation cannot silently become a body child.
template<class Emit>
void Walk(const DefaultBody& owner, std::span<const FunctionBinding> bindings,
          std::span<const SignatureCreation* const> signature, TreeCheckBudget& budget, Emit emit) {
  std::size_t next = 0;
  const auto& graph = owner.Graph();
  for (std::size_t i = 0; i < bindings.size(); ++i) {
    budget.Step(); const auto& binding = bindings[i];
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
void Copy(const FunctionBinding& source, FunctionBinding& target, TreeCheckBudget& budget) {
  target.creation = source.creation; target.child = source.child; target.property = source.property;
  budget.Array(target.captures, source.captures.size());
  std::copy(source.captures.begin(), source.captures.end(), target.captures.begin());
}
void Equal(const FunctionBinding& source, const FunctionBinding& target, TreeCheckBudget& budget) {
  Require(source.Key() == target.Key() && source.child == target.child && source.captures.size() == target.captures.size());
  for (std::size_t i = 0; i < source.captures.size(); ++i) {
    budget.Step(); Require(source.captures[i] == target.captures[i]);
  }
}
}  // namespace
std::vector<const SignatureFunctionBinding*> IndexSignatureFunctions(
    const DefaultBody& owner, std::span<const SignatureFunctionBinding> functions,
    std::size_t formal_count, TreeCheckBudget& budget) {
  Require(functions.size() == owner.SignatureCreations().size());
  std::vector<const SignatureFunctionBinding*> result;
  if (functions.empty()) return result;
  budget.Array(result, formal_count);
  for (std::size_t i = 0; i < functions.size(); ++i) {
    budget.Step(); const auto& function = functions[i];
    Require(function.parameter.value < result.size() && !result[function.parameter.value]);
    Require(function.binding.property == analysis::kNoLiteralProperty &&
            (!i || functions[i - 1].binding.Key() < function.binding.Key()));
    result[function.parameter.value] = &function;
  }
  for (const auto& creation : owner.SignatureCreations()) {
    budget.Step(); Require(creation.parameter < result.size());
    const auto* function = result[creation.parameter];
    Require(function && function->binding.creation == creation.creation);
  }
  return result;
}
std::variant<DefaultFunctions, DefaultSignatureError> PartitionDefaultFunctions(
    const DefaultBody& owner, std::span<const FunctionBinding> bindings, analysis::SemanticBudget limit) {
  try {
    TreeCheckBudget budget(limit); budget.Admit(1, sizeof(DefaultFunctions));
    const auto signature = Index(owner, budget);
    Require(signature.size() <= bindings.size());
    DefaultFunctions result;
    budget.Array(result.body, bindings.size() - signature.size());
    budget.Array(result.signature, signature.size());
    std::size_t body = 0, entry = 0;
    Walk(owner, bindings, signature, budget, [&](const auto& binding, const SignatureCreation* creation) {
      if (creation) {
        Require(entry < result.signature.size());
        auto& target = result.signature[entry++]; target.parameter = {creation->parameter};
        Copy(binding, target.binding, budget);
      } else {
        Require(body < result.body.size()); Copy(binding, result.body[body++], budget);
      }
    });
    Require(body == result.body.size() && entry == result.signature.size());
    result.allocated_bytes = budget.Bytes(); result.work = budget.Work(); return result;
  } catch (Error error) { return error;
  } catch (TreeStructureError error) { return Resource(error);
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<std::uint64_t, DefaultSignatureError> VerifyDefaultFunctions(
    const DefaultBody& owner, std::span<const FunctionBinding> bindings,
    const DefaultFunctions& result, analysis::SemanticBudget limit) {
  try {
    TreeCheckBudget budget(limit); const auto signature = Index(owner, budget);
    Require(signature.size() <= bindings.size() && result.signature.size() == signature.size() &&
            result.body.size() == bindings.size() - signature.size());
    std::size_t body = 0, entry = 0;
    Walk(owner, bindings, signature, budget, [&](const auto& binding, const SignatureCreation* creation) {
      if (creation) {
        Require(entry < result.signature.size()); const auto& target = result.signature[entry++];
        Require(target.parameter.value == creation->parameter); Equal(binding, target.binding, budget);
      } else {
        Require(body < result.body.size()); Equal(binding, result.body[body++], budget);
      }
    });
    Require(body == result.body.size() && entry == result.signature.size());
    return budget.Work();
  } catch (Error error) { return error;
  } catch (TreeStructureError error) { return Resource(error);
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
