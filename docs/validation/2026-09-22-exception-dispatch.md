# Exception Dispatch Validation

## Verification

- Fresh Debug and Release builds with `-Wall -Wextra -Werror`: 18/18 CTest tests
  passed in each configuration.
- ASan/UBSan, tools disabled: 13/13 passed (12 library tests and one CMake pin
  fixture). The limited CLI is tested separately because ASan needs large shadow
  address mappings.
- Tests cover encoded-order versus nesting priority, typed first catch versus
  later catch-all at different PCs, empty lists, half-open/zero ranges, malformed
  slices/boundaries, budgets, a small independent scan oracle, and 200/201/1024/
  8192 overlapping ranges without large quadratic comparison loops.
- CLI tests use real try metadata and cover mixed decode/flow failures in both
  orders; the file summary reports the earliest failed stage, while all method
  diagnostics and per-stage counters remain available.
- Independent specification and quality reviews covered the core, inspection
  extraction and CLI integration.

## Remaining Work

This is not source decompilation or a complete exception-aware SSA graph.
Instruction throw effects and precise abrupt states, entity/literal/module
references, closures, async/generator recovery, bounded asynchronous function
tasks, and verified JS/TS/ArkTS output per record remain. Corpus structure
coverage does not prove historical semantic equivalence or runtime behavior.
