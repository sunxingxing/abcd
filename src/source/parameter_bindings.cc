// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <new>
#include <stdexcept>

#include "parameter_origins.h"
namespace abcd::source {
ParameterOffsetResult MapParameterDebugNames(const abc::FrameLayout& frame,
                                             const abc::MethodBody& body,
                                             const abc::DebugScopes& scopes,
                                             abc::ProfileId profile,
                                             ParameterNameDomain domain,
                                             std::vector<ParameterTypeHint>* types) {
  using Error = ParameterNameError;
  try {
    if (body.instructions.empty() || frame.parameters == 0)
      return Error::kUnproven;
    const auto reserve = [&]<class T>(std::vector<T>& values, std::size_t n) {
      values.reserve(n);
    };
    std::vector<ParameterObservation> observations;
    std::vector<std::size_t> locals;
    reserve(observations, scopes.locals.size());
    reserve(locals, scopes.locals.size());
    for (std::size_t i = 0; i < scopes.locals.size(); ++i) {
      const auto& local = scopes.locals[i];
      if (local.reg < 0 ||
          static_cast<std::uint32_t>(local.reg) >= frame.registers ||
          (local.end && *local.end <= local.start))
        continue;
      const auto site = std::lower_bound(
          body.instructions.begin(), body.instructions.end(), local.start,
          [](const abc::BodyInstruction& instruction, std::uint32_t pc) {
            return instruction.offset.value < pc;
          });
      if (site == body.instructions.end() || site->offset.value != local.start)
        continue;
      observations.push_back(
          {analysis::InstructionId{
               static_cast<std::uint32_t>(site - body.instructions.begin())},
           abc::RegisterId{static_cast<std::uint32_t>(local.reg)}});
      locals.push_back(i);
    }
    if (types) types->assign(frame.parameters, {});
    if (observations.empty()) {
      if (domain == ParameterNameDomain::kLegacyWriter) return Error::kUnproven;
      ParameterOffsets absent;
      reserve(absent, frame.parameters);
      absent.resize(frame.parameters);
      return absent;
    }
    const auto observed =
        ObserveParameters(frame, body, profile, observations);
    if (const auto* error = std::get_if<Error>(&observed)) return *error;
    const auto& origins = std::get<ObservedParameters>(observed);
    std::vector<std::optional<abc::EntityOffset>> names;
    reserve(names, frame.parameters);
    names.resize(frame.parameters);
    // An entry range on the ABI slot names the formal itself. A subsequent
    // copy may have a distinct local spelling. Require SSA agreement either way.
    std::vector<bool> direct(frame.parameters);
    const auto is_entry = [&](std::size_t i) {
      const auto& local = scopes.locals[locals[i]];
      return local.start == 0 && static_cast<std::uint32_t>(local.reg) ==
          frame.first_parameter.value + *origins[i];
    };
    if (domain == ParameterNameDomain::kSourceTree)
      for (std::size_t i = 0; i < origins.size(); ++i)
        if (origins[i] && is_entry(i)) direct[*origins[i]] = true;
    // Ambiguity belongs to one ordinal. Once conflicting, it cannot be
    // resurrected by a later range; unrelated proven formals remain usable.
    enum class Hint { kAbsent, kUnique, kConflicting };
    std::vector<Hint> hints;
    reserve(hints, frame.parameters);
    hints.resize(frame.parameters);
    for (std::size_t i = 0; i < origins.size(); ++i) {
      if (!origins[i]) continue;
      auto& name = names[*origins[i]];
      if (direct[*origins[i]] && !is_entry(i)) continue;
      const auto& local = scopes.locals[locals[i]];
      const auto candidate = local.name;
      // Repeated ranges can describe the same name. Conflicting names have no
      // unique formal evidence; the final identifier/collision checks remain.
      auto& hint = hints[*origins[i]];
      if (hint == Hint::kConflicting) continue;
      if (name && *name != candidate) {
        if (domain == ParameterNameDomain::kLegacyWriter)
          return Error::kUnproven;
        hint = Hint::kConflicting;
        name.reset();
        if (types) (*types)[*origins[i]] = {};
      } else {
        if (types) {
          auto& type = (*types)[*origins[i]];
          if (hint == Hint::kAbsent) type = {local.type, local.signature};
          else {
            if (type.type != local.type) type.type.reset();
            if (type.signature != local.signature) type.signature.reset();
          }
        }
        hint = Hint::kUnique;
        name = candidate;
      }
    }
    if (domain == ParameterNameDomain::kLegacyWriter &&
        std::any_of(names.begin(), names.end(),
                    [](const auto& name) { return !name; }))
      return Error::kUnproven;
    return names;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::source
