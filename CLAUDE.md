# ABC decompiler

Use [AGENTS.md](AGENTS.md) for the task goals, engineering decisions, acceptance criteria and delivery workflow. Keep that file as the single source of project policy. Check [current progress](docs/design/source-recovery/status.md) for recovery work.

## Build and test

Use [the artifact manager](tools/artifacts.py) and the [pinned dependencies](docs/reference/dependencies.md). Inspect the actual CMake configuration for the selected checkout. Build the affected targets and run the relevant CTest suites. Use the top-level CMakeLists.txt for target and test registration.

## Architecture

The pipeline is split into layered static libraries. A lower layer never depends on a higher
one:

1. **`abcd_abc`** (`src/abc`, `include/abcd/abc`): the container/format layer. It covers the
   header, the metadata index (records, methods, region refs), string/literal entities,
   debug info and scopes, module info, and instruction decoding into strongly typed operands.
   The ISA enums and format tables are generated from the pinned upstream ISA via Ruby into
   the build tree. Never hand-write opcodes.
2. **`abcd_file` / `abcd_corpus`** (`src/corpus`): file mapping, static/dynamic detection,
   and the persistent `tests/corpus/abc-index.json` manifest (bounded hashing, atomic
   replace, locking).
3. **`abcd_analysis`** (`src/analysis`, about 100 headers): per-method semantics. Normal CFG
   and dominators are kept separate from exception dispatch (first matching try in file
   order, then first handler, as the pinned interpreter does). On top of that sit
   register/accumulator/environment flow, SSA and phi placement, and typed semantic
   operations per ISA group (calls, property reads/writes, module loads/stores, class/function
   creation, iterators, coroutines/await, …) that feed a value IR (`value_ir.h`,
   `value_import.h`, `value_simplify.h`).
4. **`abcd_source`** (`src/source`, the largest layer): the single value-tree route. Value IR →
   binding and evaluation plans → control regions (loops, exits, try trees) → `FunctionTree`
   families → `TreePrinter`. The record entry is `BuildRecordSource` → `BuildRecordTree`. It covers
   function/class/method emission, captures, module imports/exports, and partial output that
   is explicitly marked incomplete. The design contracts are in `docs/design/source-recovery/`
   (README, `value-ir.md`, `source-tree.md`, `acceptance.md`, `function-tree-output.md`).
5. **`abcd_structure`** (`src/structure`): record-level output, covering record paths and file
   names, module/class/global/scope writers, and source identity. One file per record.

Each semantic step has its own design note in `docs/design/*.md` (one feature per file) and a
format/runtime citation in `docs/reference/*.md`. Consult the relevant notes when changing behavior.
