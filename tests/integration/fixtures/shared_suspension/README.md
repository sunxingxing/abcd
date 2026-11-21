# Shared continuation after suspension

Each input has two branches that suspend independently before entering one
shared tail. The callback passed as `tail` receives the value or caught
reason of the current activation. The generator cases also test completion
injected through `next`, `throw`, and `return`, including when a `finally`
callback overrides the pending completion. Two activations may suspend at
once and then resume in the opposite order.

The tests run the source oracle and reject a deliberately incorrect program.
They run the same oracle on complete decompiled JavaScript. A pending fixture
must reproduce the exact diagnostic chain, method entity, creator and
creation PC pinned in `compiler.json`. CTest marks the case skipped with
zero decompiled comparisons. A future complete result must pass the
behavioral checks for that fixture.

| Fixture | Original method entity | O0 suspension PCs → tail call PC | O2 suspension PCs → tail call PC |
| --- | ---: | --- | --- |
| `await` | 372 | 39, 81 → 121 | 24, 53 → 78 |
| `await_catch` | 378 | 39, 81 → 129 | 26, 55 → 94 |
| `generator` | 376 | 92, 153 → 206 | 72, 117 → 152 |
| `generator_finally` | 384 | 99, 168 → 278 | 78, 127 → 213 |
| `async_generator_finally` | 390 | 95, 271 → 463 | 77, 216 → 374 |

The PCs were checked using `abc_semantic INPUT METHOD --instructions`. For
generators the table omits initial suspension. For async generators it
lists the two suspensions while preparing the values for yield.

## Run and regenerate

Run from the repository root with `abc_structure` built.

```sh
ctest --test-dir build -V -R '^shared_suspension_'
```

The DevEco Studio `es2abc` binary and source/bytecode hashes are recorded in
`compiler.json`. The compiler reports bytecode version `24.0.0.0`. To
regenerate an artifact in the repository root, set `fixture` to the name
from the table, `optimization` to 0 or 2, and `compiler` to the recorded
compiler path.

```sh
root=tests/integration/fixtures/shared_suspension
"$compiler" --module --merge-abc --extension=js --opt-level="$optimization" \
  --record-name="$fixture" --source-file="$fixture.js" \
  --output="$root/$fixture-O$optimization.abc" "$root/$fixture.js"
```

The baseline verifies both await fixtures and the O0 plain generator. The
O2 plain generator and both finally fixtures reproduce
`FunctionEmitError::kKind`. Their reference-oracle results are available
before the decompiler reaches the shared continuation.
