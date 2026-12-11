# Source Body Corpus Probe

Exit 0 means the inspection completed, not that rejected bodies were recovered.
Input/hash/header/index/decode failures still cause a nonzero exit. Semantic or
structuring refusals are expected probe outcomes counted separately. Static
exclusions reuse the validated manifest; source-paired files are never consulted.

The five paired ABC files contain 2,111 methods, with 277 ready and 1,834 rejected:
`Immersive/modules.abc` 111/644, `MultiCommunityApplication/modules.abc` 107/936,
`pasteboard/modules.abc` 22/219, push-kit `modules.abc` 32/281 and `widgets.abc`
5/31. These are body eligibility counts, not paired-source equivalence checks.

The writer checks call-type/frame layout and uses unique hypothetical local
register bindings, then invokes the actual acyclic source path, including
constant resolution, preflight and streaming. It does not declare/initialize
those bindings or recover wrappers. Body readiness is therefore conditional on
ABI and scope recovery, not proof that a standalone function is semantically
correct. Historical runtime equivalence and Ark execution remain unverified.

## Next Work From Evidence

Each rejected method contributes only its first obstacle in analysis order.
These are not total opcode frequencies or predicted incremental success counts.
Prioritize binding/capture identity, module/global resolution and call/receiver
semantics, with real method fixtures. Loop and exception recovery remain required.
Do not optimize the displayed ratio by suppressing obstacles or counting partial
bodies as complete records. No per-record files are produced by this tool.

## Resource and Regression Contracts

One decoded body and its source analyses are live at a time. Fixed-width register
names and views have a separate 64 MiB payload budget admitted before allocating
fixed arrays; allocator overhead remains inside the process ceiling. There is no
per-name allocation or body-sized source buffer. Histograms use typed error
variants and optional opcode keys. Only JSON serialization uses category text.
The histogram contains first obstacles, not an unbounded list of method errors.
Instruction lookup for an obstacle is binary search, not a repeated method scan.

CLI tests cover successful return and regional-string rendering, frame underflow, unsupported array
creation, cycles, exception regions, name-budget exhaustion, malformed bytecode
and static exclusions.
Cycles and exception regions have no misleading opcode attribution. Full Debug
CTest passed 51/51; the new CLI test also passed in Release. Three full-corpus
runs produced identical readiness counts, source bytes and obstacle histograms.
The memory result applies to this synchronous probe only,
not the unfinished async/parallel full-record decompiler.
