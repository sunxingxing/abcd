# Catch state for a literal inside a Phi operand

The protected call evaluates the literal before it can suspend. The successful
comparison and the handler each provide an incoming value at the join. The
regression observes lookup, argument reads, receiver, rejection, result
comparison and catch dispatch. The decompiler receives the ABC only.

Regenerate from this directory with the pinned DevEco compiler.

```sh
compiler=/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc
for type in array object; do
  for opt in 0 1 2; do
    "$compiler" --module --merge-abc --opt-level="$opt" \
      --record-name="try_$type" --source-file="try-$type.js" \
      --output="try-$type-O$opt.abc" "try-$type.js"
  done
done
shasum -a 256 -c SHA256SUMS
```

Compiler SHA-256 is `4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`.
