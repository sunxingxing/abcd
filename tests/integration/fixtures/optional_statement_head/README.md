# Optional chains at ExpressionStatement head

The original JavaScript is the behavior oracle. The decompiler receives the
compiled ABC only. The regression checks that statement-level optional chains
whose leftmost base is an object literal (including empty objects, dotted
prefixes, chained continuations and loop initializers hoisted to standalone
statements under O2) are parenthesized as required by ECMA-262
ExpressionStatement lookahead, while preserving receiver (`this`) binding,
nullish short-circuiting, non-callable errors, throw ordering and
unparenthesized value positions.

Regenerate from this directory with the pinned DevEco compiler.

```sh
compiler=/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc
for opt in 0 1 2; do
  "$compiler" --module --merge-abc --opt-level="$opt" \
    --record-name=optional_statement_head --source-file=optional_statement_head.js \
    --output="optional-statement-head-o$opt.abc" optional_statement_head.js
done
shasum -a 256 -c SHA256SUMS
```

Compiler SHA-256 is `4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`.
