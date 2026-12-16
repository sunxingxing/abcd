# Shared continuation fixtures

The cases are compiled separately so a refusal in one case never prevents
observing the output of another. Run `ctest -R '^shared_continuation_'`.
Each registered O0/O1/O2 case verifies the source and ABC hashes. The test compares
emitted JavaScript with the paired source, including effect traces, results and
throw identity. A confirmed typed refusal uses CTest skip 77. A newly complete
record must pass the behavior checks to pass that test.

To regenerate a fixture, use the compiler pinned in `manifest.json` with
`--module --merge-abc --extension=js --record-name=NAME --source-file=NAME.js
--opt-level=LEVEL --output=NAME-OLEVEL.abc NAME.js`. `ark_disasm` can show the
original protected cleanup ranges. The iterator differential's throwing-cleanup
cases enter cleanup on an original throw. The two normal-return cleanup copies
are within protected ranges in these fixtures. Testing throws out of those
copies requires their original bytecode dispatch as the oracle.

`shared_continuation_arkui_test` additionally uses the local paired Pasteboard
ABC when present. It runs the decompiled `ProgressBar.initialRender` with
controlled registration and callback scheduling. Its expected trace comes from
the SDK-normalized `ProgressBar.ts`; it tests this behavior in Node with ArkUI
stubs.
