# Measured ISA ledger

2026-10-26：源码恢复只以 `language_source_v10` 为目标。省略语言选项与
`--language-source` 完全等价；制品和 receipt 仍发布精确版本名。
`--language-arithmetic`、`--language-numeric`、`--language-constructors`
已移除，任何组合/顺序均在文件访问前报 typed usage error。此变更选择既有 V10，
不新增语言前提；底层 pinned-runtime 分析事实保持原义。历史 Source V1–V10
身份与前提谓词保留，旧 receipt 不会被静默升级。

当前 ledger 只测量 `language_source_v10`；默认输出按生产 binary 指纹分目录，
显式 `--output` 仍严格校验缓存身份。旧合同的证据不会被改标或计入 V10。

This is test tooling, not an admission table. No production source is selected by
an opcode name, fixture path, classification, or diagnostic string.

CTest passes the configured build root and executable directory to the ISA
scripts, including for multi-config generators. For a manual run, build
`isa_coverage_probe` and `abcd` in the managed `artifacts/build/regression`
profile, or set `ABCD_ISA_BUILD` to your build directory. Set `ABCD_ISA_BIN`
when the executables are in a configuration subdirectory.

```sh
python3 tests/isa/coverage_matrix.py --root . --output /private/tmp/isa-coverage
```

The driver reads `harmony-exploration-2026-10-12`, the five paired ABCs under
`samples/abc_with_code`, and ABC fixtures under `tests/`.
Untracked local inputs under `tests/samples/` are excluded. Sources and paired-source text are not engine
inputs. Only ABC paths are passed to production tools.

For every input, `abcd` runs once under each requested contract, before
raw measurement. Recovery manifests are checked against the ABC fingerprint and
contract. The recovery cache belongs to a specific production binary and flag
set; use another output directory after changing that binary. Raw caches also
include the probe binary hash. A nonzero probe exit is recorded, never hidden as
an empty successful scan.

```sh
artifacts/build/regression/isa_coverage_probe --catalog
artifacts/build/regression/isa_coverage_probe input.abc previous/manifest.json v4/manifest.json
```

The second command streams JSONL directly, including record and reported method
failures. The manifest arguments are optional for raw-only use. The driver also
independently joins the recovery fields in its compressed occurrence stream.
The method status is `not_individually_reported` if production record recovery
does not report it separately. Record completion is not invented as a standalone
method result or a per-instruction semantic oracle.

## Evidence and classification

* `rows` contains all 332 variants, including unobserved ones.
* `profile_rows` contains the separate `(profile, opcode)` measurements. The
  variant display's `profiles` embeds these same rows. Never transfer success
  from one profile to another.
* Raw lift is the per-instruction semantic lifter. Coroutine protocol
  instructions (await/suspend/resume/settle and their deprecated forms) have
  their own typed production lifter, `LiftCoroutineInstruction`, which is
  consumed by async/generator normalization. When the semantic lifter refuses
  one of them as kUnsupportedInstruction under a supported profile, the probe
  reports that typed coroutine result (`semantic_family`
  `abcd::analysis::Coroutine`). A profile refusal is never overridden.
  CREATEGENERATOROBJ and SETGENERATORSTATE have no per-instruction lifter and
  stay refused here.
* `SupportedUnverified` means at least one raw lift succeeded and that occurrence
  belongs to a complete record. This is partial evidence, not universal opcode
  support or execution coverage. The per-profile lift distribution remains.
* `SupportedVerified` requires raw lift success, current complete recovery, and
  an imported successful occurrence oracle in that same ISA profile. A green
  method/record or registry label alone never suffices. The 332-row display is
  existential and lists `verified_profiles`; `profile_rows` is authoritative for
  profile-specific coverage. Other profiles keep their own classification.
* `node` records a complete record tested by a registered differential suite,
  not a claim that every instruction/branch executed. `ark_round_trip` records
  a separate matched recompiled event. `ark_runtime` remains null: no Ark VM is
  available. These layers must not be described as interchangeable.
* `UnsupportedPremiseFree`, `NeedsDecision`, and `NonExecutable` require a reviewed
  semantic justification. Refusal alone never selects one of these categories.
* `Unmeasured` includes never-seen variants and measured variants lacking enough
  classification evidence. It does not mean the raw probe was not run.

`current_first_refusal` means a production first refusal located exactly at the
original method/PC of that instruction. It is NOT a claim that implementing that
opcode resolves the record: a supported call may carry a control/ownership
refusal. `unsupported_first_refusals` separately selects the typed semantic
unsupported-instruction cause. Unlocated/synthetic/unmatched failures remain in
`unattributed_first_refusals`; PC zero is a real location, not an absence default.

`coverage_manifest.json` registers the 28 constructed extended-branch refusals.
The ledger runs `isa_constructed_branches_test` before accepting NonExecutable
classification, then independently checks the runtime citation hash, fixture
hash, raw typed refusal and both record refusals. Only the measured profile is
classified; no runtime/Node pass is imported for these instructions. Registry checks reject stale hashes, missing decoded opcodes, and
skipped or undocumented oracle passes. Refusals cannot become verified support.

## Storage and work

The probe retains one immutable metadata index and one decoded method, releases
each method before the next, and streams one instruction JSON object at a time.
It uses the existing 128 MiB metadata / 64 MiB body / 16 MiB dispatch allowances;
annotation scratch is 1 MiB. Each supplied recovery manifest is limited to 1 MiB
on disk, with a separate 64 MiB DOM/index allowance. Register ranges remain
compact; they are never expanded into argument-sized arrays. Typed semantic
roles are serialized from the returned semantic variant, not reconstructed from
opcode names. `normal_commit` is a normal-success write; exception exits use the
original first-match dispatch and before-commit state.

The driver runs one child at a time and keeps per-variant counters and distinct
record sets, not per-instruction objects. Raw and enriched JSONL are gzip streams
in the output directory. Catalog grouping is indexed, not a variant-by-occurrence
cross product. Hashing uses 1 MiB chunks. Production recovery keeps its own
existing limits. The probe reports its measured RSS; on Darwin the shared process
limit helper explicitly reports that an address-space limit was not established.

The generated large JSON remains untracked (`build/isa-coverage/coverage.json`);
copy `matrix.json` there after a complete run. The Markdown variant table is
checked in at `docs/design/source-recovery/isa-coverage.md`.

The generated ledger classifies the 28 non-executable variants only in the
measured 12.0.6 profile; it does not transfer a fixture's observation to other
profiles. `validate_non_executable` also rejects a successful lift, a mismatched
runtime-evidence ID, missing record refusal, or a stale citation hash. The raw
probe includes the fixed-size `non_executable` witness on its refusal row.

## Deprecated-profile evidence

`deprecated_variants.json` records all 47 deprecated variants across the six
explicit `builder.Profile` layouts. Run `ctest --test-dir artifacts/build/release -R
isa_deprecated_evidence_test --output-on-failure`; regenerate the 282 ABCs and
measurements with `python3 tests/isa/deprecated_variants_test.py --generate`.
The test cross-checks SDK `ark_disasm`, `abc_decode`, and production per-op raw
lifting/recovery. For ABC `9.0.0.0` and `11.0.2.0`, it compares the live lift
and recovery results with the checked `12.0.6.0` results for the shared
encodings. The older profiles' recorded semantic refusals document the original
measurement. The registry's Unmeasured assertion does not grant support;
the matrix classifies each real `(profile, variant)` observation separately.
No runtime pass is claimed. Handler, baseline and AOT metadata citations and
known path differences are in
[the evidence note](../../docs/design/source-recovery/isa-deprecated-evidence.md).

## Occurrence oracle transactions

`coverage_manifest.json::oracle_producers` names existing CTest differentials.
The matrix runs them serially in a fresh `oracle-run-*` directory with
`ABCD_ISA_ORACLE_DIR` set. The shared test-only
`tests/support/isa/oracle_evidence.{py,mjs}` writer is called **after** differential
assertions. CTest success, a non-skipped JUnit case, a positive executed-case
count and a committed evidence file are all required. Tests behave normally
without the environment variable. No production target imports this code.

Evidence retains ABC, emitted source, evaluation-only source, manifest and
SHA-256 identities for the producer, writer, production engine and raw probe;
Node version, tested contract and approved observation exclusions are recorded.
For a multi-record input, the producer must explicitly list covered record IDs.
It cannot certify unrelated complete records. The occurrence stream joins on
`(ABC sha256, ISA profile, record, method, original PC, contract)`, then checks
the current decoded variant, raw semantic family and complete recovery again.
Skipped/refused/stale/wrong-profile evidence never counts as a pass.

The round-trip writer uses pinned es2abc at `--opt-level=0`, SDK ark_disasm and
the **same production probe** on the recompiled ABC. Method identity must be
unique on both sides (encoded name, kind, formal slots), and the full ordered
semantic-family sequence, refined by nested typed expression/operator kinds,
must agree. Correspondence is positional only after those checks. No LCS,
register renaming, width equality or branch/exception normalization is used to
manufacture a match. Method ambiguities, sequence differences and compilation
failures are retained in `round-trip.json`, with exact commands/tool hashes;
they remain null oracles. This is deliberately conservative and is weaker than
whole-bytecode equality. The existing real-lexer string-export adaptation is
applied only at the SDK compilation boundary and logged. An ordinal match is
not an Ark execution oracle.

Transactions are streamed as gzip JSONL and joined through a SQLite index with
16 MiB page cache. Retained round-trip rows have a prepaid 64 MiB byte allowance,
a 65,536-event per-method cap, and a 1 MiB input-row cap; admission precedes
retention. Exhaustion records a resource mismatch, never round-trip success.
Importer JSON metadata is capped at16 MiB and each occurrence at1 MiB.
`isa_oracle_import_test` covers stale artifacts, incomplete recovery, refusal,
wrong identity/profile, skipped Node evidence, forged round trips and exact
200/201/400/800 event-budget boundaries.

`isa_verified_variants_test` checks SDK-generated XOR/exponent/index-lookup
sources at default/O0, and constructed current/deprecated indexed Get and strict
Set encodings. The compiler currently emits by-value operations for these
numeric access sources, so the distinct index encodings use the existing typed
ABC builder. The C++20 driver checks the frozen corpus with `abc_decode`,
compares original and recovered Node observations, rejects an index mutation
and probes 200, 201, 400 and 800 indexed operations. The separate
`isa_verified_variants_sdk_test` checks pinned tool digests, compiler replay
and SDK disassembly. It reports a skip when the pinned tools are unavailable.

## Round-2 recovery fixtures

`isa_recovery_variants_test` checks default, O0 and O1 inputs under
`tests/fixtures/isa/recovery/`. The manifest pins source and SDK hashes,
commands, observed opcodes and the expected recovery outcome. The C++20
driver compares runtime observations and checks mutations before publishing
evidence for complete records. `isa_recovery_variants_sdk_test` separately
replays compilation and disassembly using the pinned tools. Optimized-body refusals are asserted separately and supply no oracle.
Primitive-key computed super and BigInt pool literals are independently checked
by `super_read_test` and `isa_pool_super_test`, including exact resource limits.
The semantic restrictions, remaining lift-ok targets and runtime differences
requiring decisions are in
[isa-coverage-round2.md](../../docs/design/source-recovery/isa-coverage-round2.md).
No new contract or LDNEWTARGET behavior is enabled.

## Round 3 / LanguageSourceV7

Latest measured variant display: **132 SupportedVerified / 62 SupportedUnverified /
110 Unmeasured / 28 NonExecutable** (`build/review/isa-r3/matrix.json`). Fifteen
variants moved forward and none backward at the variant or profile level. The
new rows verify separately in 12.0.6 and 24.0.0; no evidence is transferred.

`isa_native_frame_test` checks 30 constructed exported-function ABCs and
three SDK fixtures (default, O0 and O1). The C++20 driver rebuilds the
constructed inputs, checks the engine decoder and compares Node observations.
`isa_native_frame_sdk_test` separately verifies the pinned SDK digests,
recompiles the three SDK fixtures and disassembles all 33 inputs. Missing
tools skip only this second test. Node evidence cannot establish an SDK
round trip when the pinned tools are absent. To reproduce the frozen fixture
set, append `--generate new_directory` to the test executable's normal
arguments with the pinned tools available. This reconstructs the ABCs in a
new directory and verifies their digests against the existing manifest.
New-target interpreter differences are explicitly excluded under V7; Ark runtime
is null. Literal descriptors, strict receiver behavior, getter/setter/key effects,
freshness and rest copying remain compared. Hand-written evaluation oracles are
never engine inputs. Builder function kinds/exports are test-only typed layout.

V7 has four separate approved predicates: tagged templates, object spread, object
rest and new.target. Only new.target is consumed this round. The other three
remain recovery gaps until their construction/event certificates exist; registry
labels cannot authorize them. Implicit-this Get/strict Set uses ordinary member
operations and has no new premise. The C++ owner/operand verifier tests mutate
receiver/key/scope and exercise exact resource boundaries, including split blocks.

Strict `grouping_bytecode.py` reference/recovery compilation in both modes yields
30 exact records, two LDFUNCTION differences, zero unverified. Those differences
are the oracle's unchanged module binding versus the actual immutable function
self value; see the [round note](../../docs/design/source-recovery/isa-coverage-round3.md).
The occurrence writer retains 210 unmatched events as null round-trip evidence,
and imports 31 strict matched events. Full-file equality, event-family evidence
and Node differential remain distinct.

## Round 4 private object spread

`isa_object_spread_source_test` produces occurrence evidence for current and
historical `COPYDATAPROPERTIES`, in both 12.0.6 and 24.0.0 profiles. Two pinned
SDK default/O0 records and four constructed records must complete under V7.
Node checks field/overwrite order, nullish and primitive sources, symbols,
throwing operands, inherited setters and discarded spreads. The approved
accessor-descriptor copy difference is explicitly excluded from the Ark
claim; no Ark runtime evidence is invented. All other compared effects remain
asserted. Previous contracts retain a typed refusal.

The construction certificate is the existing LiteralPlan, extended with typed
copy definitions and normal destination-result identities. `object_spread_test`
checks its independent verifier, source/recovery mutations and 200/201/400/800
copy/block-split variants with exact admitted budgets. The raw semantic test
also checks that the result inherits destination facts rather than assuming a
Language result. Refreshed current/deprecated measurement rows retain their
original ABC hashes.

The ledger in `build/review/isa-r4` has 134 SupportedVerified, 62
SupportedUnverified, 108 Unmeasured and 28 NonExecutable rows. Only the two
CopyDataProperties variants move, with independent evidence in profiles 4 and 6.
Tagged-template construction and object-rest recovery are still gated. See
[the round note](../../docs/design/source-recovery/isa-coverage-round4.md) for the
additional, unapproved Proxy-unwrapping difference in the object-rest runtime.

## V7 object-rest evidence (coverage round 5)

`isa_object_rest_source_test` runs SDK default/O0 declaration and assignment
patterns, computed string keys, a 260-key WIDE SDK source, empty rest and
constructed normal/WIDE encodings
in profiles 12.0.6 and 24.0.0. Ten registered ABCs must complete. Dynamic String
key snapshots are recompiled, independently re-certified and executed again;
private value-sequence keys avoid the frontend identifier-spelling discrepancy.
The 200/201/400/800-key SDK cases also complete. It supplies Node evidence through
the shared occurrence writer. Set-vs-CreateDataProperty and Proxy unwrap are the two explicit
V7 exclusions; neither a runtime pass nor an exact recompile pass is invented.
Dynamic frontend key mismatches and missing original coercibility evidence stay
refused. The raw/value/surface proof and precise limitations are documented in
[isa-object-rest.md](../../docs/design/source-recovery/isa-object-rest.md).

The round-5 object-rest ledger is **138 SupportedVerified / 61
SupportedUnverified / 105 Unmeasured / 28 NonExecutable** (912 ABCs, no probe
failures). Four variants move: both rest widths and PatternNonCoercible from
Unmeasured, plus CreateEmptyArray imm16 from SupportedUnverified. No variant or
profile moves backwards. The ten fixture evidence files contain 182 Node cases,
7,289 Node occurrence attestations, 15 exact ordered-event round-trip matches
and 7,274 null round-trip entries. Ark runtime remains null. Additional SDK
200/201/400/800 and dynamic default/O0 re-certification checks are tests, not
transferred occurrence evidence. Tagged-template and RegExp recovery are still
unimplemented in this working-tree round.

## Intrinsic RegExp evidence (coverage round 6)

`isa_regexp_source_test` covers both intrinsic widths with constructed modules
in 12.0.6 and 24.0.0, plus pinned SDK default/O0 modules. Raw runtime flag bits
are distinct from the frontend lexer enum. The native literal validator is
conservative: unproven syntax and source-spelling differences remain typed
refusals. SDK literals lower to a global RegExp constructor, so the intrinsic
round-trip event mismatch stays a null oracle. Node verifies fresh identity,
matching, flags, source and lastIndex without suppressing observations.
See [isa-regexp.md](../../docs/design/source-recovery/isa-regexp.md).

Coverage-6 RegExp result: **143 Verified / 58 Unverified / 103 Unmeasured /
28 NonExecutable**, 920 ABCs, no probe failures or backward verified-profile
moves. Eight complete RegExp records provide 1,342 Node cases and 1,674
occurrence attestations; 775 recompiled events match and 899 remain null.
The two intrinsic widths are verified in profiles 4 and 6. Three already-lifted
imm16 variants gain profile-6 Node evidence from the SDK fixtures. Tagged
GETTEMPLATEOBJECT still has no production recovery or new oracle evidence.


## Tagged-template construction (coverage round 7)

`isa_templates_source_test` covers SDK default/O0 plain and member tags,
String.raw, invalid escapes, nested tags, ordered/throwing substitutions and a
throwing tag. A 140-property-site SDK function forces GETTEMPLATEOBJECT imm16.
Four independently constructed modules cover both widths in profiles 4 and 6.
All eight records complete and pass Node syntax and differential checks.
The only Node exclusions are V7's indexed descriptor enumerability and repeated
site-object identity. No Ark runtime result is claimed.

`template_construction_test` independently re-derives fresh/private
raw/cooked/carrier identities, ordered own definitions, exact first-argument
consumption and exception dispatches. Tree/recovery tests reject raw/cooked,
use, call-ownership, missing-event and exception mutations. Normal and phased
variants and 200/201/400/800 quasi/string exact budgets pass. The SDK end-to-end
scale test covers the same site counts and string lengths. A single SDK tag
with 200+ substitutions still reaches the unrelated WIDE_CALLRANGE refusal;
its pinned operand-offset disagreement is documented in
[isa-template-construction.md](../../docs/design/source-recovery/isa-template-construction.md).

The regenerated ledger is **149 SupportedVerified / 55 SupportedUnverified /
100 Unmeasured / 28 NonExecutable**, with 928 ABCs, 1,358,413 instructions and
no probe failures or backward profile moves. Both GETTEMPLATEOBJECT widths
become verified in profiles 4/6; DEFINEFIELDBYVALUE becomes verified in profile 6.
CALLARGS2, CALLARGS3 and CALLTHIS3 gain occurrence-bound Node evidence as well.
The eight evidence transactions record 172 cases and 1,863 Node occurrence
attestations: 1,074 exact ordered-event round-trip matches and 789 null entries.
Ark runtime remains null. Raw lifting of historical GETTEMPLATEOBJECT is
measured, without transferring current-profile Node evidence to it.

Strict source-oracle/recovered-source grouping_bytecode comparisons (default and O0 separately) give six exact
whole-record matches and two differences at each level. In those two SDK
records all nine callable methods match exactly; only module-entry function
installation order differs because the existing recovery emits independent
function declarations in name order. The tool retains those as differences,
not normalized passes. Source-declaration/export adaptation is applied on both
sides; no register, branch, handler or instruction normalization is used.

## Round 8: wide argument ranges and super stores

Language-source uses V8. Only WIDE_CALLRANGE needs the separately approved
ISA/C++/AOT layout premise: the pinned asm stub reads the high count byte as the
first register. The six related layouts have independent path citations in
`isa-wide-range-calls.md`. Ordinary/member/named/constructor and derived-super
fixtures cover 200/201/256/300/400/800 arguments, including templates with that
many substitutions. Each stress construct is a separate record: combining all
800-argument methods exceeds the existing aggregate family budget; no budget is
raised. Raw arrow-super keeps its explicit accumulator constructor; native
lexical-super recovery remains refused until the enclosing receiver/newTarget
correspondence is proven.

The four super-store variants retain strict super lookup and explicit receiver
identity. `isa-super-stores.md` documents why primitive keys and an inert RHS
are required by the current proof: Ark resolves the super reference after RHS,
standard JS before it. No new premise is inferred. Only complete,
differential-tested occurrences feed `isa_wide_calls_source_test` and
`isa_super_stores_source_test` into the oracle importer; refusal fixtures do not.

## ISA round 9: literal prototypes and script/throw boundaries

The regenerated ledger is **159 SupportedVerified / 54 SupportedUnverified /
91 Unmeasured / 28 NonExecutable**. Both SETOBJECTWITHPROTO widths and
CREATEOBJECTWITHBUFFER_IMM16 gain SDK-profile occurrence evidence; no previously
verified profile is lost. `isa_object_proto_source_test` covers four complete
SDK records, four precise refusal records, and 200/201/400/800 allocation scaling.
`object_proto_scale_test` rechecks exact byte/work admission and independent
ownership/tree mutations. Native prototype setters are distinct typed literal
mutation effects, not data properties or object spread. No new predicate is used.

`isa_global_evidence_test` records ten **non-module** SDK probes. The current
source route emits metadata only for these executable scripts; this must not be
read as a NonExecutable opcode classification or a successful source oracle.
The bytecode/runtime exposes global lexical activation/TDZ and unresolved sloppy
write differences, so native script publication stays unimplemented pending a
separate decision and script-scope proof.

`isa_throw_evidence_test` preserves exact current throw-protocol boundaries.
The valid O0 derived-constructor record supplies a Node oracle. Its default
form retains the pre-existing CatchRegionError::kHandlerShape refusal. The SDK
`delete super.x` probe compiles to delete-this; Node observes the difference and
**no** successful oracle is emitted for that pair. THROW_NOTEXISTS is the
missing delegated-iterator throw-method TypeError, not a global ReferenceError.
Const writes, register-named Hole guards and invalid-super protocols retain
source/binding/generator refusals; this throw family is not complete.

Commands/hashes, runtime citations, the native prototype certificate and all
remaining obligations are in
[isa-globals-prototype-throws.md](../../docs/design/source-recovery/isa-globals-prototype-throws.md).
Generated JSON and full acceptance logs remain under `build/review/isa-r9*`.


## ISA round 10: V9 script entry (partial)

The ledger is **164 SupportedVerified / 53 SupportedUnverified / 87 Unmeasured /
28 NonExecutable**, from 1,074 ABCs and 1,572,511 instructions. Forward moves
are TRYSTGLOBALBYNAME (both widths), STTOGLOBALRECORD,
STCONSTTOGLOBALRECORD, and STOBJBYNAME_IMM16 (SDK profile 6). No variant or
verified profile moves backward. Raw lifting now reaches all five global-write
encodings through the production register-effect/operand adapter; constructed
fixture snapshots record this measured change rather than stale refusals.

`--language-source` selects V9 and the independent `GlobalScripts()` predicate;
old contracts retain their meanings. Script entry is a separate source route,
with a fresh original-graph declaration/scope certificate, common semantic and
family verification, and a printer ownership seal. It never fabricates a module.
Eight lexical/class/error/closure SDK fixtures and two sloppy-write fixtures
complete (default/O0); the latter assert the approved difference and supply no
successful Node oracle. Eight var/function SDK fixtures remain at the precise
`ScriptScopeError::kHostGlobalAccessor` gate: entry STGLOBALVAR invokes a host
setter, unlike native global declaration instantiation. This additional
difference is awaiting a user decision, not silently included in V9.

The 40-input cohort contains **zero executable script entries**, so its counts
stay 605/620 and 542/620, with no completed text changes. Across all measured
fixtures there are 34 records selected as script entries: 12 complete, 22
refused; these include historical and constructed probes. No Ark runtime pass
is claimed. The machine-readable oracle now binds script/module source mode to
record identity and verifies runner dependency hashes. Strict original-ABC
round trips report 4 exact / 6 differ / 0 unverified; differences remain visible
and are explained in [isa-global-scripts.md](../../docs/design/source-recovery/isa-global-scripts.md).

Full evidence and the pending boundary are in that note and
[language-source.md](../../docs/design/source-recovery/language-source.md).
The new CTests are `script_scope_test`, `script_scope_scale_test`,
`isa_global_scripts_source_test`, and `isa_global_scripts_scale_test`.


## ISA round 11: global hoisting and constructor argument carriers

The V9 GlobalScripts predicate now includes the user-approved entry accessor
[[Set]] difference. All 18 registered script ABCs complete, including the eight
previous var/function gates, while previous flags continue refusing script
recovery. Node evidence lists all three approved differences; no Ark execution
is inferred from these Node runs.

`isa_construct_spread_source_test` covers both NEWOBJAPPLY widths and a wide
STOWNBYVALUE cursor commit with complete SDK records. The existing independently
verified dense private-array plan now supplies a native constructor argument
carrier. It uses V1 for the inner spread, not the V5 APPLY-only premise.
Unknown constructors retain kConstructorIdentity. Elisions and forged cursor /
owner / constructor evidence are rejected; 200/201/400/800 exact budgets and SDK
stress cases are registered as scale tests.

`isa_misc_evidence_test` registers real default/O0 source-emission probes for
namespace imports, dynamic imports, array patterns, Symbol, computed anonymous
property stores and computed class keys. It asserts actual decoding, SDK
disassembly and current source causes, without supplying successful oracles for
refusals. These families are not all implemented: CLOSEITERATOR still needs a
whole array-pattern completion proof; computed class-key conversion still needs
its definition-time ownership; namespace request/type and captured binding
correspondence remain unimplemented. Arbitrary dynamic-import coercion, mutable
Symbol replacement, numeric name-setting and native/CJS namespace replacement
have documented runtime differences and are not admitted.

See [isa-misc-constructors.md](../../docs/design/source-recovery/isa-misc-constructors.md)
for citations, exact scope, remaining obligations and round-trip explanations.

The round-11 ledger is **171 Verified / 51 Unverified / 82 Unmeasured /
28 NonExecutable**, from 1,092 ABCs and 1,574,098 decoded instructions. Seven
profile-6 promotions are LDGLOBALVAR/STGLOBALVAR, NEWOBJAPPLY both widths,
STOWNBYVALUE both widths and CREATEARRAYWITHBUFFER_IMM16. No prior verified
profile moves backward. Global scripts supply 16 evidence artifacts / 44 Node
cases; constructor spreads supply four / 64. Strict original-ABC comparisons
are 7 exact / 15 reported differences / 0 unverified after the documented
export-alias adaptation. Detailed differences and unfinished misc obligations
remain in the design note; neither a refusal nor an unexplained comparison is
counted as support.
