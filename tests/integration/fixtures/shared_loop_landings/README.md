# Shared forward landings after a loop

The loop exits to three destinations. The `enter` guard can bypass the entire
loop and enter the first destination. Each landing retains its own effects.
The second function additionally carries values through the original loop
edges. The test checks callback order, values and exceptions at each event.

Regenerate from this directory with the pinned DevEco compiler.

```sh
compiler=/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc
for opt in 0 1 2; do
  "$compiler" --module --merge-abc --opt-level="$opt" \
    --record-name=shared_loop_landings --source-file=shared_loop_landings.js \
    --output="shared-loop-landings-o$opt.abc" shared_loop_landings.js
done
shasum -a 256 -c SHA256SUMS
```

Compiler SHA-256 is `4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`.
