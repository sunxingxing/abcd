# Retained fallback in a member-call argument

Independent JavaScript source oracles; the engine receives only the ABC files.
Generated 2026-10-14 by the installed DevEco SDK compiler (ABC 24.0.0.0):

```sh
compiler=/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc
"$compiler" --module --merge-abc --opt-level=0 --record-name=retained --source-file=retained.js --output tests/integration/fixtures/retained_call_selection/retained.abc tests/integration/fixtures/retained_call_selection/retained.js
"$compiler" --module --merge-abc --opt-level=0 --record-name=twice --source-file=twice.js --output tests/integration/fixtures/retained_call_selection/twice.abc tests/integration/fixtures/retained_call_selection/twice.js
```

SHA-256:

- retained.abc: `4d116d8ce55568b0f19ef79bf4a8c82daaa75e9b38841c932feb45589229c863`
- twice.abc: `31cab4e54db393594a5a8793708dbc16f7a06f9462daa688a2613ef0650a137b`

The test first checks actual `CALLARG0`, runtime `ISTRUE` / `ISFALSE`,
conditional branch and `CALLTHIS3` bytecode, with the member lookup before the
child call. `direct`, `copied`, `and` and `nested` keep the selected fallback
from a parameter; no effectful RHS producer lives in that arm. The nested
case adds an ordinary call around the selected value.

The engine exports the entire record under both flag sets. Node compares 104
function/mode results, exception constructors and complete effect traces:
callee getter, earlier argument, child call, optional outer argument call,
later argument and invocation; true/false/null/undefined/object results;
throwing getters/calls; replacing the callee during the child call; receiver
identity and receiver-state mutation. A throwing `valueOf` must never run for
ToBoolean. Twelve mutants duplicate/drop the child, invert short-circuit,
unbind the receiver, move a later getter earlier or repeat the member lookup.
The oracle does not compare error messages or stacks. These functions have no
finally, so there is no original-JS/ABC inlined-finalizer discrepancy to mask.

`twice.abc` has two sibling retained-result selections in one call. Since
2026-11-03 it is a positive differential: neither selection can be proved alone
(the other lies between it and the call), so each is a reference-only consumer
that the call's joint reference route proves and commits as one interval. The
deferred Round-46 joint predicate/keep-edge admission is unchanged. Mutants
that reorder an arm, unbind the receiver or repeat the later getter are detected.

Rebuild O1 inputs from the repository root.

```sh
/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc --module --merge-abc --opt-level=1 --record-name=retained --source-file=retained.js --output=tests/integration/fixtures/retained_call_selection/retained-O1.abc tests/integration/fixtures/retained_call_selection/retained.js
```

SHA-256 `044d8d445887c345eaa00cbcb4f5c34a28b55f0cfb099c26f758716de31e52c0`

```sh
/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc --module --merge-abc --opt-level=1 --record-name=twice --source-file=twice.js --output=tests/integration/fixtures/retained_call_selection/twice-O1.abc tests/integration/fixtures/retained_call_selection/twice.js
```

SHA-256 `546b1f0580e8890daff01d10d890d1e4c26598c2ec2ace0fd6641d746279136c`
