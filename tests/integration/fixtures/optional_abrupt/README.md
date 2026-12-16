# Optional calls before abrupt completion

The O2 loop has separate null, undefined and call exits with the same return
payload. The optional member reference must evaluate once, before its argument.
A successful or skipped call reaches the common return or throw. The test
also checks iterator closing and the cleanup order of an enclosing `finally`.
The SDK keeps the return path's inline cleanup in the try range. The test
checks the two exception edges and expects the handler's cleanup to run if
that inline call throws.

Regenerate from this directory with the pinned DevEco compiler.

```sh
compiler=/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc
for opt in 0 1 2; do
  "$compiler" --module --merge-abc --opt-level="$opt" \
    --record-name=optional_abrupt --source-file=optional_abrupt.js \
    --output="optional-abrupt-o$opt.abc" optional_abrupt.js
done
shasum -a 256 -c SHA256SUMS
```

Compiler SHA-256 is `4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`.
