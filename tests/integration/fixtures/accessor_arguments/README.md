# Accessors in member-call arguments

The original JavaScript is the behavior oracle. The decompiler receives the
compiled ABC only. The regression checks that the method lookup precedes
argument evaluation, keeps the original receiver through replacement of the
method, and preserves property order, getter behavior and observable throws.

Regenerate from this directory with the pinned DevEco compiler.

```sh
compiler=/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc
for opt in 0 1 2; do
  "$compiler" --module --merge-abc --opt-level="$opt" \
    --record-name=accessor_arguments --source-file=accessor_arguments.js \
    --output="accessor-arguments-o$opt.abc" accessor_arguments.js
done
shasum -a 256 -c SHA256SUMS
```

Compiler SHA-256 is `4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`.
