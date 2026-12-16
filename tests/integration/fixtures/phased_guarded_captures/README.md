# Phased guarded capture reads

Independent ES module source oracle and real DevEco es2abc output. These inputs
exercise a captured named hole-check covered by the child function's handler,
with its parent creating the function before the captured `let` store.

Compiler: `/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc`, ABC 24.0.0.0.
From the repository root (substitute `read`, `forward`, or `write` for NAME):

```sh
/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc \
  --module --merge-abc --opt-level=0 --record-name=NAME --source-file=NAME.js \
  --output tests/integration/fixtures/phased_guarded_captures/NAME.abc \
  tests/integration/fixtures/phased_guarded_captures/NAME.js
```

Verified with `abc_semantic FILE METHOD --instructions`:

| File | Method | Original input evidence |
|---|---:|---|
| read | 395 | `ldlexvar` PC 23, named hole guard PC 25; guard dispatches to handler PC 106 |
| forward | 462 | `ldlexvar` PC 10, named hole guard PC 12; guard dispatches to handler PC 23; the middle function 406 forwards without a lexical read |
| write | 384 | guarded read PCs 13/15, unguarded `stlexvar` PC 25, guarded read PCs 27/29; handler PC 40 |

Build `join-O0.abc` and `join-O2.abc` from `join.js` using
`--record-name=join --source-file=join.js --extension=js --target-api-version=12`
and `--opt-level=0`, `--opt-level=1` or `--opt-level=2`. The catch retains the previous value
if the TDZ guard fails and the new value if a later operation throws.

`phased_guarded_captures_cli_test` compares the engine's source with these JS
files under Node using the default route and the compatibility spelling
`--language-source`.
It checks before/after-initialization values, exception constructor
(`ReferenceError`), catch local-state staging, finally log order, and forwarding.
It detects declaration hoisting, deletion of the checked read, and corrupted
catch staging.

Message boundary: es2abc lowers native lexical TDZ reads to the same throwing
hole-check protocol. The Node oracle compares exception constructors and
control/value/log traces, **not** error messages or stacks, and does not claim to
execute the ABC in Ark. Recovery IR tests independently check exception and
success-value correspondence, including mutations of the projection.

SHA-256:

```
5c17d2cd7a04f051b021a94ef7aafabd99866aa179d53b98319bab72bbd43cdc  forward.abc
4dec819560f5177ab1e6985098ffab2985e7e1c8cc4f80b45d5c446672e0a4d1  read.abc
09388f5ba0aab304a0d3a52c0115cabb3546f0672dbaf3ba709284404a0d9f76  write.abc
ebde44ba2a09c023f0efd23cbb370f8efac49d5cbb5d3771b22b4d79a9056b72  join-O0.abc
67330c9edaa4b81c07a6821efddfc9c55710c1f64ba6a1d66603021f2570b096  join-O2.abc
```


Rebuild the O1 variants in this directory with the same SDK compiler
(SHA-256 `4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`).

```sh
for source in *.js; do
  name=${source%.js}
  set -- --module --merge-abc --opt-level=1 --record-name="$name" --source-file="$source"
  if [ "$name" = join ]; then set -- "$@" --extension=js --target-api-version=12; fi
  es2abc "$@" --output="$name-O1.abc" "$source"
done
```
