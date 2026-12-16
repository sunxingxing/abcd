// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CAPTURE_PRESERVATION_H_
#define ABCD_SOURCE_CAPTURE_PRESERVATION_H_

#include "abcd/abc/method_lookup.h"
#include "abcd/source/method_context.h"
#include "abcd/analysis/capture_effect.h"
#include "abcd/source/printed_source.h"

namespace abcd::source {
enum class PrivateReceiver { kUnproved, kEntryThis };
struct CapturedPrivateAccess {
  abc::MethodPosition method;
  abc::CodeOffset pc;
  analysis::CapturedSlot cell;
  // Identity only, independent of the receiver's brand or object kind.
  PrivateReceiver receiver = PrivateReceiver::kUnproved;
  analysis::LexicalAddress address;
  std::optional<analysis::PrivateFieldAction> action;
  std::optional<analysis::PrivateMethodLoad> method_load = {};
};
struct PrivateCaptureTarget {
  abc::CodeOffset creation;
  abc::MethodPosition method;
};
struct CapturedLexicalRead {
  abc::CodeOffset creation;
  analysis::CapturedSlot cell;
  // Candidate key in the same captured frame. The installation owner
  // checks it against the actual instance brand and method interval.
  std::optional<std::uint16_t> private_key = {};
};
struct BufferedMemberOccurrence {
  abc::CodeOffset creation;
  abc::MethodPosition method;
  std::uint32_t property;
};
struct CapturedBaseInitializer;
enum class CaptureDetail { kWrites, kPrivateAccesses };
struct CapturePreservations {
  std::vector<analysis::CapturePreservation> sites;
  // Only requested by the private-name owner. Separate template addresses
  // from creation sites, so creating the same template twice shares its uses.
  std::vector<CapturedPrivateAccess> private_accesses;
  std::vector<PrivateCaptureTarget> private_targets;
  std::vector<CapturedLexicalRead> lexical_reads;
  std::vector<BufferedMemberOccurrence> buffered_members;
  std::uint64_t work_units = 0;
  std::size_t AllocatedBytes() const {
    auto bytes = sites.capacity() * sizeof(analysis::CapturePreservation) +
        private_accesses.capacity() * sizeof(CapturedPrivateAccess) +
        private_targets.capacity() * sizeof(PrivateCaptureTarget) +
        lexical_reads.capacity() * sizeof(CapturedLexicalRead) +
        buffered_members.capacity() * sizeof(BufferedMemberOccurrence);
    for (const auto& site : sites)
      bytes += site.writes.capacity() * sizeof(analysis::CapturedSlot);
    return bytes;
  }
};
// Inspect reachable child templates once per target. Propagate captured writes
// and unknown effects through actual creation contexts. No source inputs.
// State storage indexes reachable targets only; unrelated file methods do not
// induce a per-constructor census. Target queries use a bounded balanced index.
// Unsupported children yield no certificate; resource exhaustion is explicit.
std::variant<CapturePreservations, SourceFailure> ProveCapturePreservation(
    const abc::MethodBody& body, const MethodConstants& constants,
    const abc::MethodLookup* methods, CaptureDetail = CaptureDetail::kWrites);
// Optional original base-entry proof. The caller borrows the results only
// until it has matched the constructor and retained slot to its class site.
std::variant<CapturePreservations, SourceFailure> ProveCapturePreservation(
    const abc::MethodBody&, const MethodConstants&, const abc::MethodLookup*,
    CaptureDetail, std::vector<CapturedBaseInitializer>&);
}  // namespace abcd::source
#endif  // ABCD_SOURCE_CAPTURE_PRESERVATION_H_
