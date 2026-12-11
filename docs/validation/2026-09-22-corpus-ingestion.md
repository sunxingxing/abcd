# Corpus Ingestion Verification

Scope: header layouts, streaming fingerprints, classification, persistence and
reuse. **No method decoding or source decompilation has been performed.**

## Verification Gates

- Debug with `-Wall -Wextra -Werror`: 7/7 CTest executables passed.
- Release with the same warnings: 7/7 passed; checks do not depend on `assert`.
- ASan/UBSan library configuration: 6/6 passed. CLI omitted because ASan shadow
  address-space reservation is incompatible with the normal process ceiling.
- Tests cover reader transactions, dynamic/static header bounds, checksum and
  positive static evidence, probe budgets, read-only file lifetime/mutations,
  FIFO rejection, manifest schema consistency, lock conflicts, failed-write
  preservation, duplicate content, content/rule invalidation, root preservation,
  and directory-symlink suffixes.
- Spec and quality review findings were fixed using failing regressions before
  implementation changes. Final root-symlink regression was independently rerun
  by the quality reviewer.

Observed toolchain: GNU C++ 13.3.0, CMake 3.28.3, OpenSSL 3.0.13, zlib 1.3.
JSON dependency identity is pinned in `docs/reference/dependencies.md`.

## Remaining Acceptance Work

Dynamic inputs still require record/method indexing, profile-specific
instruction decoding, bounded asynchronous method requests, precise exception/
effect/closure semantics and JS/TS/ArkTS generation. Each record needs its own
output file. Full output coverage, behavioral validation and complete-process
memory measurements remain unproven. Static classifications are exclusions,
not decompilation successes.

See the [local classification workflow](../../tests/corpus/README.md).
