// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_TREE_PRINT_FAILURE_JSON_H_
#define ABCD_SOURCE_TREE_PRINT_FAILURE_JSON_H_
#include "abcd/source/tree_print_failure.h"
#include "tree_failure_json.h"
#include "concurrent_failure_json.h"
namespace abcd::source {
inline nlohmann::json TreePrintFailureJson(const TreePrintFailure& f) {
  nlohmann::json j{{"kind",static_cast<unsigned>(f.kind)}, {"site",static_cast<unsigned>(f.site)},
    {"written_bytes",f.written_bytes},{"location",TreeLocationJson(f.location)}};
  if(const auto* cause=std::get_if<TreeStructureError>(&f.cause))j["structure_error"]=static_cast<unsigned>(*cause);
  if(f.obligation)j["obligation"]=static_cast<unsigned>(*f.obligation);
  if(f.concurrent)j["concurrent"]=ConcurrentJson(*f.concurrent);
  if(f.owner)j["owner"]=f.owner->value;
  if(f.anchor)j["anchor"]=f.anchor->value;
  return j;
}
inline std::optional<TreePrintFailure> ParseTreePrintFailure(const nlohmann::json& j) {
  std::uint32_t kind,site;
  if(!j.is_object()||!FailureNumber(j,"kind",kind)||kind>static_cast<unsigned>(TreePrintError::kInvalidLiteral)||
      !FailureNumber(j,"site",site)||site>static_cast<unsigned>(TreePrintSite::kGuardedMemberCall)||!j.contains("location"))return {};
  TreePrintFailure f{static_cast<TreePrintError>(kind)};f.site=static_cast<TreePrintSite>(site);
  if(j.contains("structure_error")){std::uint32_t n;if(!FailureNumber(j,"structure_error",n)||n>static_cast<unsigned>(TreeStructureError::kContract))return {};f.cause=static_cast<TreeStructureError>(n);}
  if(j.contains("obligation")) {
    std::uint32_t n;
    if(!FailureNumber(j,"obligation",n)||n>static_cast<unsigned>(TreeObligation::kForOfRecovery))return {};
    f.obligation=static_cast<TreeObligation>(n);
  }
  auto location=ParseTreeLocation(j["location"]);if(!location)return {};f.location=*location;
  if(!FailureOptionalId(j,"owner",f.owner)||!FailureOptionalId(j,"anchor",f.anchor))return {};
  const auto number=[](const nlohmann::json& value,const char* key,std::uint64_t& out){
    if(!value.contains(key)||!value[key].is_number_unsigned())return false;out=value[key].get<std::uint64_t>();return true;
  };
  std::uint64_t written;
  if(!number(j,"written_bytes",written)||written>SIZE_MAX)return {};f.written_bytes=written;
  if(j.contains("concurrent")){f.concurrent=ParseConcurrent(j["concurrent"]);if(!f.concurrent)return {};}
  return f;
}
}
#endif
