// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "abcd/native/recover.h"

namespace abcd::abi {
// Linux arm64 LP64, svc #0. Read the sealed pre-transfer values once per
// physical site. Unknown operands stay absent even for recognized requests.
inline void PublishLinuxMappings(std::span<const native::Point> graph,
                                 const native::RegisterFacts& facts,
                                 artifact::Source& source) {
  using Purpose = native::RegisterFacts::Purpose;
  using Request = artifact::MappingRequest;
  auto remaining = std::span{facts.reads};
  while (!remaining.empty()) {
    const auto site = remaining.front().instruction;
    Request request{graph[site].Word(site) * 4, Request::Action::kMap};
    Request::Operand* operands[]{&request.address, &request.length, &request.protection,
                                 &request.flags, &request.descriptor, &request.file_offset};
    bool recognized = false;
    do {
      const auto& read = remaining.front();
      remaining = remaining.subspan(1);
      if (read.argument == 8 && read.purpose == Purpose::kEnvironmentConstant) {
        recognized = read.value == 222 || read.value == 215;
        if (read.value == 215) request.action = Request::Action::kUnmap;
      } else if (read.argument < 6) {
        if (read.purpose == Purpose::kEnvironmentConstant)
          operands[read.argument]->constant = read.value;
        else if (read.purpose == Purpose::kEnvironmentInput)
          operands[read.argument]->entry_register = static_cast<unsigned>(read.value);
      }
    } while (!remaining.empty() && remaining.front().instruction == site);
    if (!recognized) continue;
    if (request.action == Request::Action::kUnmap)
      request.protection = request.flags = request.descriptor = request.file_offset = {};
    source.mapping_requests.push_back(request);
  }
}
inline constexpr native::EnvironmentConvention linux_arm64{
    (1u << 8) | 0x3fu, PublishLinuxMappings, 8, 0};
}  // namespace abcd::abi
