# Lexical environment renewal

The manifest pins the compiler/disassembler identities and each source/ABC hash.
Commands use the same `--module --merge-abc --extension=js --record-name=...`
`--source-file=... --output=... --opt-level=0` form as object_methods.

- `renewal.js`: body-reset cells, multiple captured slots, old-cell mutation,
  calls during the next initializer, shared object identity and primitive
  payloads, nested fresh-entry environments, continue/break/throw, await and
  rejection. Closures run both synchronously and after suspension/loop exit.
- `finally.js`: ordinary finally with captured body cells. The existing
  guarded catch-payload proof closes cleanup rethrow domains on the new route;
  no source finally semantics are assumed from syntax or a local opcode shape.
- `fresh.js`: for-of/for-in/while captures retain their existing source route.
  Its output is also compared byte-for-byte with the baseline engine.
- `header.js`: captured header-copy binding with initialization before the
  first header and increment after the replacement copy.
- `header-update.js`: O0, O1 and O2 combine `continue`, exception handling and
  an update callback that mutates the old generation before the next read
  of the pending generation. The oracle checks old writes, the step input,
  returned closures and callback failures.
- `late-capture.js`: O0, O1 and O2 retain a guarded read of `result` in a
  callback registered before the current iteration stores `result`. The
  initial environment contains Hole. The replacement environment copies the
  preceding iteration's value. When the registration calls the callback
  synchronously, the first iteration throws and the next returns the previous
  result. A delayed callback reads the cell of its own iteration. The Node
  oracle covers 24 traces per variant, including a named first-iteration
  `ReferenceError`, initialized `undefined`, and load failures.
- `mixed.js`: O0, O1 and O2 combine a deferred TDZ declaration outside the loop
  with a certified body reset inside the loop. Either declaration must retain
  its own store and scope.
- `writable-capture.js`: reading and writing callbacks share the same
  generation. A write to the previous iteration during registration must
  leave the current copy unchanged. The O0/O1/O2 fixture has a reference
  independently compared with the original disassembly, including TDZ writes,
  an actual `undefined` value, synchronous calls, delayed writes and throws.
  The regression executes 1,024 behavior comparisons per variant and detects
  a shared-cell mutant.
- `writable-update.js`: an effectful loop update invokes an older writer
  after the original snapshot and restore. The next iteration sees the
  copied value. The test detects copying at the next iteration header as a
  separate mutation, including when each iteration has a distinct binding.
  It executes 3,072 behavior comparisons per variant.

`tests/integration/environment_renewal.mjs` runs 390 Node comparisons of original
and emitted modules. It compares return/throw identity, old closure writes,
ordering logs and suspension/rejection behavior. User-error messages are
compared; VM errors are compared by constructor name.

`tests/unit/analysis/environment_renewal_test.cc` checks semantic body and
certificate mutations. The geometric scale test compiles generated loops with
100, 200, 201, 400, and 800 captured cells. It checks a transfer and reset per
cell, one index entry per original phase, and a fixed number of frame phi
inputs as the loop's lexical width grows. The wider cases exercise wide slot
and environment encodings. The decompiler receives the compiled ABC.
