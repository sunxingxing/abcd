# Activation-local staged literals

The pinned DevEco compiler identity and source/ABC hashes are in `manifest.json`.
Compile each of `loops.js` and `caught.js` from the repository root:

```
/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc --module --merge-abc --opt-level=0 --output=tests/integration/fixtures/staged_activation/loops.abc tests/integration/fixtures/staged_activation/loops.js
/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc --module --merge-abc --opt-level=0 --output=tests/integration/fixtures/staged_activation/caught.abc tests/integration/fixtures/staged_activation/caught.js
```

`staged_activation_source_test` exports `loops.abc` with the production engine,
checks the emitted module with Node, and compares it against the source oracle.
The tests cover conditional RHS effects, zero/multiple iterations, independent
loops before/after construction, nested fresh allocations, distinct object
identities, and exceptions during initialization (constructor type and traces).
No source file is an engine input. This is ordinary JS evidence, not Ark VM execution.

`caught.abc` exercises a handler that can abandon an unfinished private
object. Its feedback edge returns to the surrounding loop header. Reaching
the field again takes a fresh allocation. The behavior comparison covers
exceptions from a field read, the consumer, and the handler itself.

The unit test also covers a separate loop on the abandoned path and rejects
an early observation, re-entry at the allocation before completion, and
repetition of a definition within one allocation. The test exercises
200/201/400/800 fields and exact byte/work budgets during construction and
independent verification.

Run the `o1_commands` in `manifest.json` from this directory to regenerate the O1 inputs. The same behavior checks run at both levels.
