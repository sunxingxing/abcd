# Module reads before conditional call arguments

`main.ts` reads two live module bindings before the optional arguments of a
member call. The compiled guard belongs to its read. It must retain its
original exception dispatch and must not create a second source operand.

All four ABCs use the es2abc compiler pinned in
`tests/fixtures/isa/construct_spread/manifest.json`. Compile `main.ts` with
`--module --merge-abc --extension=ts --target-api-version=18
--record-name=guardedModuleArgument --source-file=main.ts --opt-level=2`. For the O1 pair use `--opt-level=1` and `--output=<variant>-O1.abc`.
For the eager variant, compile a temporary copy replacing `import lazy` with
`import` and keep `--source-file=main.ts`.

| Artifact | SHA-256 |
|---|---|
| `lazy-O2.abc` | `12d06ec60affb3402bde96b681c4f0eb3fe7c7740dc7f315b436f01123143cf7` |
| `eager-O2.abc` | `b1c01e2045861d52b285c9bcc3eea8f6b9bbe14c61b6ab30b6da16d5e67bf39b` |

The Node comparison changes the imported values from getters. It checks the
captured argument values, their order, receiver identity, and exceptions.
The Ark artifact must retain its lazy imports. The Node harness uses eager
syntax to execute the same call behavior.
