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
- `header.js`: captured header-copy binding remains a deliberate typed
  `kEnvironment` / `kAmbiguousJoin` / `kSourceScope` refusal.
- `late-capture.js`: O0 and O2 retain a guarded read of `result` in a
  callback registered before the current iteration stores `result`. The
  initial environment contains Hole. The replacement environment copies the
  preceding iteration's value. When the registration calls the callback
  synchronously, the first iteration throws and the next returns the previous
  result. A delayed callback reads the cell of its own iteration. This
  observable carry remains a typed `kSourceScope` refusal.
- `mixed.js`: O0 and O2 combine a deferred TDZ declaration outside the loop
  with a certified body reset inside the loop. Either declaration must retain
  its own store and scope.
- `writable-capture.js`: reading and writing callbacks share the same
  generation. A write to the previous iteration during registration must
  leave the current copy unchanged. The O0/O2 fixture has a reference
  independently compared with the original disassembly, including TDZ writes,
  an actual `undefined` value, synchronous calls, delayed writes and throws.
  The regression checks the precise current refusal and detects a shared-cell
  mutant. It requires 1,024 behavior comparisons per variant once source is
  available.
- `writable-update.js`: an effectful loop update invokes an older writer
  after the original snapshot and restore. The next iteration sees the
  copied value. The test detects copying at the next iteration header as a
  separate mutation, including when each iteration has a distinct binding.
  It requires 3,072 behavior comparisons per variant once source is available.

`tests/integration/environment_renewal.mjs` runs 390 Node comparisons of original
and emitted modules. It compares return/throw identity, old closure writes,
ordering logs and suspension/rejection behavior. User-error messages are
compared; VM errors are compared by constructor name.

Owned semantic-body/certificate mutations and resource/work negatives live in
`tests/unit/analysis/environment_renewal_test.cc`. The geometric scale producer
compiles temporary real JS methods in a temporary directory; it never modifies
these fixtures or corpus ABCs. Wide slot/environment formats are exercised at
400 and 800 captured cells. Neither source text nor paired evaluation source is
passed to the decompiler.
