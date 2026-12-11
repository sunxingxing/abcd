# Dynamic Record Index Verification

Scope: dynamic class/record inventory, inline member traversal, method ownership,
method names and lazy code locations. **No instructions, exception tables or
function semantics have been decoded. No decompiled source has been produced.**

## Findings Resolved

- Absent field/proto tables use paired
  reserved words. The pinned writer confirms this version-12+ convention; mixed
  sentinels and old-profile omissions remain errors.
- Review caught string-capacity/transient-allocation accounting and tag-order
  gaps. Regression tests now cover these alongside permitted annotation repeats.
- Pinned UTF conversion code emits four-byte sequences for surrogate pairs.
  Tests cover those, six-byte surrogate pairs, encoded NUL and invalid encodings.
- A directory-symlink regression demonstrated reads outside a selected root.
  `OpenBeneath` now traverses held directory descriptors with `O_NOFOLLOW` at
  every relative component; parent and absolute paths are rejected.
- A test fixture unlinked an open file before parsing, changing ctime and
  intermittently triggering `kFileChanged`. Cleanup now occurs after parsing;
  the implementer verified 50 repeated focused runs.

## Gates and Limits

- Debug: 9/9 CTests passed with warnings treated as errors.
- Release: 9/9 CTests passed with warnings treated as errors.
- ASan/UBSan: 7/7 library CTests passed. CLI excluded because ASan shadow
  reservations conflict with the ordinary address-space cap.
- Tests include 200/201 region and record cases, regional owner/proto resolution,
  foreign skipping, duplicate class offsets, malformed strings/LEB/tags/code
  bounds, budget exhaustion, stale content/rules, inherited lower memory limits
  and directory symlink traversal.
- Independent specification and quality reviews completed; identified findings
  were fixed and re-reviewed.
- Sorting and binary region lookup avoid the upstream per-reference linear
  region search. Costs scale with table sorting, metadata traversed and names
  materialized; this is not a benchmark of instruction or semantic recovery.

All observed dynamic versions (9.0.0.0, 11.0.2.0, 12.0.2.0, 12.0.6.0 and
13.0.1.0) passed this metadata stage. This does not certify their ISA or semantic
profiles. Next work is typed instruction/operand and exception decoding, bounded
asynchronous method tasks, semantic recovery, one JS/TS/ArkTS file per record,
and behavioral validation. The full user objective remains unfinished.
