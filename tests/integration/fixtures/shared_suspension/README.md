# Shared continuation after suspension

Each input has two branches that suspend independently before entering one
shared tail. The callback passed as `tail` receives the value or caught
reason of the current activation. The generator cases also test completion
injected through `next`, `throw`, and `return`, including when a `finally`
callback overrides the pending completion. Two activations may suspend at
once and then resume in the opposite order.

The tests run the source oracle and reject a deliberately incorrect program.
Every fixture must produce complete source with the original method and
creator entities recorded in `compiler.json`. The recovered functions also
run in Node to check control flow, callback effects, and resume order.

| Fixture | Original method entity | O0 suspension PCs → tail call PC | O1/O2 suspension PCs → tail call PC |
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
from the table, `optimization` to 0, 1 or 2, and `compiler` to the recorded
compiler path.

```sh
root=tests/integration/fixtures/shared_suspension
"$compiler" --module --merge-abc --extension=js --opt-level="$optimization" \
  --record-name="$fixture" --source-file="$fixture.js" \
  --output="$root/$fixture-O$optimization.abc" "$root/$fixture.js"
```

The tests verify both await fixtures and both synchronous generator fixtures
at O0, O1 and O2. In the pinned synchronous finally ABCs, a throw from
`return()` cleanup reaches the enclosing handler and runs cleanup again.
Ark Previewer confirms that a successful second call preserves the first
exception, and a throwing second call replaces it. The source reference
runs cleanup once in Node.

Both asynchronous finally ABCs also repeat cleanup after a throw from
injected RETURN. Their explicit source return
uses the value from the VM's await resume regardless of whether that
resume carried a rejection. Ark Previewer observes the exact rejection
object in the completed iteration result, without reading its `then`
property. A synchronous throw while evaluating the return expression, or
a rejected value passed to the iterator's `return()`, still rejects.
Complete output for these fixtures is an `.ets` module. When the DevEco
Previewer and compiler are available, the tests compare Ark traces from
the pinned ABC with traces from the emitted module recompiled at O0, O1 and O2.
Each input runs 32 Ark scenarios per recompile, including rejection identity
and cleanup reentry. Without Previewer, CTest still runs the source and Node
checks, including the `.ets` output requirement.
