# Replaying a selected construction

`main.ts` is an independent source for conditional arguments to a method call.
Its arguments combine guarded imports, optional property reads, and a
conditional conversion with an empty-object fallback. The verifier must
reconstruct the same original arm even when the final placements also allow
ordinary conditional discovery.

Both ABC inputs were compiled with the DevEco Studio es2abc binary pinned in
`tests/fixtures/isa/construct_spread/manifest.json`. From this directory, use
`--module --merge-abc --extension=ts --target-api-version=18
--record-name=constructionReplay --source-file=main.ts --opt-level=N
--output=main-ON.abc main.ts`, replacing `N` with `0`, `1` or `2`.

| Artifact | SHA-256 |
|---|---|
| `main-O0.abc` | `c7ad9f0f3fbfadc2b1fb01e91cfca15e8b9a65784c88d1ea60c106e0c6bee961` |
| `main-O1.abc` | `5442bc9010d78a85718fcaea8c26ef75ec475d784b0408f1ca1f4b8f64a99d7c` |
| `main-O2.abc` | `5442bc9010d78a85718fcaea8c26ef75ec475d784b0408f1ca1f4b8f64a99d7c` |

The test checks that the exported artifact retains its lazy imports. For Node
execution it adapts the imports to eager syntax and provides the same mocks
to the original and recovered methods. It compares receiver identity, values,
getter and call order, and exceptions.
