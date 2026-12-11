# Creation Binding Corpus Validation

## Paired Files

| ABC | Bound Sites | Local / External Captures |
| --- | ---: | ---: |
| Immersive/modules.abc | 402 | 152 / 250 |
| MultiCommunityApplication/modules.abc | 765 | 317 / 448 |
| pasteboard/modules.abc | 151 | 47 / 104 |
| push-kit clientdemo modules.abc | 164 | 85 / 79 |
| push-kit clientdemo widgets.abc | 25 | 11 / 14 |

No sendable DEFINEFUNC sites were encountered in these five inspected paired
files. This is not an absence proof for excluded methods or class creation.

## Verification and Remaining Work

Full Debug CTest passed 57/57; the new creation-binding unit test passed
ASan/UBSan. An independent read-only review found no implementation correctness
issue. Its unreachable CLI coverage gap was filled; direct CLI coverage for
sendable counters and lookup construction failure remains absent, with the
underlying operations covered by unit tests.

The next dependency is cross-function captured-binding substitution, not a
method-to-one-parent shortcut. Distinct sites and fresh loop instances must
remain distinct. Value/Hole/TDZ recovery, source closures, class/literal-buffer
creation, exceptions/resumption and per-record publication remain required.
This synchronous probe's RSS does not establish the unfinished parallel
decompiler's complete memory bound. No recovered record is claimed.
