# Literal commits in compound predicates

`conditions.js` is compiled input, never supplied to the decompiler. The engine
exports from `conditions.abc`; the independent Node oracle uses the original JS.
On 80515095 this record stops at m437 (`branch`), TreeFlowError::kPlacement:
the second condition contains a private buffered literal and its own-definition
commits. The fixture exercises both disjunction and conjunction, an if statement,
selected return values, and a nested literal. It preserves the same event family
as o2/10579 m11217 without its UI/capture dependencies.

The differential compares values, exception constructors and full effect traces
for flags/results, throwing flag/callee/argument/body/arm getters, a callee
replaced during argument evaluation, receiver identity and a prototype setter
that must not run for the literal's own property. Both source contracts run
144 scenarios each. Six actual source mutations per output must be observed;
none is accepted merely because a replacement regex matched. Node runs generated
source, not ABC; no Ark runtime execution is claimed.

Pinned DevEco compiler SHA-256:
`4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`.

Reproduce from the repository root:

```sh
/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc \
  --module --merge-abc --opt-level=0 --record-name=conditions --source-file=conditions.js \
  --output tests/integration/fixtures/decision_literal/conditions.abc \
  tests/integration/fixtures/decision_literal/conditions.js
```

`manifest.json` pins both source and ABC hashes. The C++ test separately constructs
and decodes equivalent register-copy/block-split forms, rechecks initial semantics
and all recovery projections, mutates ownership/origin/order/branch disposition,
and checks exact byte/work boundaries at 200/201/400/800 independent predicates.

`lazy_arguments.js` covers nested literal operands and array initializers in
an async short-circuit condition. Build with the same compiler using
`--module --merge-abc --extension=js --record-name=lazy_arguments
--source-file=lazy_arguments.js`, `--target-api-version=12 --target-api-sub-version=beta3`
or `--target-api-version=18`, and `--opt-level=0`, `--opt-level=1` or `--opt-level=2`. The four ABC
files are exported through the record CLI. The Node oracle replaces the lazy
import in both sources with the same supplied binding. It checks short-circuit
coverage, argument values, access order and exception identity across 72 cases
per ABC. This substitution excludes module loading itself from the comparison.
