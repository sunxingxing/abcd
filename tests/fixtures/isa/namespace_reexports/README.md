# Namespace reexports

Independent source fixture for regular namespace imports plus two namespace
reexports of the same request. The data URL is a self-contained native ESM module;
no network access is needed. A user binding exercises synthesized-name collisions.

`manifest.json` pins compiler and source/ABC hashes and exact four build commands.
`tests/integration/namespace_reexports.mjs` compares original and recovered modules
with 15 observations per configuration and rejects three source mutants. These
Node observations are distinct from Ark execution and real application acceptance.
The decompiler receives only ABC inputs, never the source oracle.
