# Argument prefixes inside a predicate snapshot

The method reference is captured before the argument's write and re-read.
The call returns a value tested twice, so recovery may save its result in the
first test. Both the operand-order census and the independent effect interval
must include the call's existing argument prefix at that occurrence. The
computed reference, intervening barrier and later argument exercise adjacent
schedules. The behavior test replaces the receiver during the write and
injects an exception at each observable point.

Regenerate with the pinned DevEco compiler from this directory.

```sh
compiler=/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc
for opt in 0 1 2; do
  "$compiler" --module --merge-abc --opt-level="$opt" \
    --record-name=argument_prefix_snapshot --source-file=argument_prefix_snapshot.js \
    --output="argument-prefix-snapshot-o$opt.abc" argument_prefix_snapshot.js
done
shasum -a 256 -c SHA256SUMS
```

Compiler SHA-256 is `4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`.
