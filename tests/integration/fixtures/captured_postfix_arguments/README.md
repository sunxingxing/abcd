# Captured postfix updates in call arguments

`source.js` is compiled with the pinned DevEco `es2abc` using `--module
--merge-abc --extension=js --record-name=captured_postfix --source-file=source.js`,
with `--target-api-version=12 --target-api-sub-version=beta3` or
`--target-api-version=18`, and `--opt-level=0`, `--opt-level=1` or `--opt-level=2`.
`manifest.json` records the compiler and input hashes.

The record exporter must retain both updates and the outer member reference.
The separate Node oracle compares the original and recovered source for three
closure invocations per case. It observes receiver identity, getter order,
numeric conversion, rebinding during argument evaluation, updates after
abrupt calls, and the old value used by the comparison.
