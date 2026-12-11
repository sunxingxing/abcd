# DEFINE source progress, 2026-09-23

Revision: `323a0b7` (after `6247094`, `11f8781`, and `0d1a82a`).
Reference: pinned `OpenHarmony-v7.0-Release` in
`docs/reference/openharmony-v7.0-release.lock.json`.

## Verified behavior

- All 14 v7 DEFINE-related wire forms have typed operands and checked
  normal-completion register effects. This does not prove source equivalence.
- A proved fresh, unescaped object in a linear function body can emit named
  `DEFINEFIELDBYNAME`/`DEFINEPROPERTYBYNAME`, encoded unsigned-index
  `CALLRUNTIME_DEFINEFIELDBYINDEX`, and
  `CALLRUNTIME_DEFINEFIELDBYVALUE` with a still-live `LDA_STR` key. The last
  form refuses unknown and overwritten keys. Other DEFINE source admission
  remains as listed in `docs/design/define-instructions.md`.
- `ctest --test-dir build --output-on-failure -j4`: 143/143 passed. The
  `object_buffer_js_test` Node oracle covers own descriptors, inherited setter
  exclusion, `__proto__`, numeric key order, and the maximum unsigned key.
- `abc_structure` on paired Immersive `modules.abc` emitted 5 of 45 executable
  record files; process peak RSS was 11,141,120 bytes. This sample is not a
  full-corpus memory proof or evidence that other records are complete.

The body probe tests per-method eligibility, not complete ESM record export,
module linkage, runtime behavior for every method, or combined peak memory of
all future workers. The complete goal remains open. Dynamic `ToPropertyKey`
effects, private names/brands, sendable class identity, historical execution
profiles, and many global/branch/exception preludes remain refusal paths.
