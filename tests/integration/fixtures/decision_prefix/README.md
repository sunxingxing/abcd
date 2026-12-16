# Statement prefixes and initialized receiver checks

`loop.ts` has two paths to a shared return. One enters a loop directly before
the second test. `receiver.ts` exercises a derived receiver captured by an
arrow that constructs ordered call arguments inside a catch. `relay.ts`
exercises the same receiver proof through a lexical cleanup before a native
iteration, while a user catch retains actual failures.

Use the es2abc compiler pinned in `tests/fixtures/isa/construct_spread/manifest.json`.
From this directory compile `NAME.ts` with
`--module --merge-abc --extension=ts --target-api-version=18
--record-name=NAMEDecisionPrefix --source-file=NAME.ts --opt-level=N
--output=NAME-ON.abc NAME.ts`, substituting the names and optimization levels
below.

| Artifact | SHA-256 |
|---|---|
| `loop-O0.abc` | `cf4f296c5e4fc48df1a6e5fb634ca0b3cf1cff3c90cf888fae9082885a1dbcf8` |
| `loop-O1.abc` | `8cad6ba9c27b3271536599c260ae28de346b6deed53ab372e0888ddeb3f84edb` |
| `loop-O2.abc` | `8cad6ba9c27b3271536599c260ae28de346b6deed53ab372e0888ddeb3f84edb` |
| `receiver-O1.abc` | `943e60d575dfae74571c583a0313ea0607d7c450cada5a35f01b180c886c13d9` |
| `receiver-O2.abc` | `943e60d575dfae74571c583a0313ea0607d7c450cada5a35f01b180c886c13d9` |
| `relay-O0.abc` | `8e0463684cb15f39d6e47391055f8e399d72c884c073142a05af03749964404e` |
| `relay-O1.abc` | `14efcfaee3116c5eb1e11d49dc3d88edce4a8949e42d247412944a8eaefcd4b7` |
| `relay-O2.abc` | `14efcfaee3116c5eb1e11d49dc3d88edce4a8949e42d247412944a8eaefcd4b7` |

The Node oracle exercises direct and loop paths, short-circuiting, detached
arrows, argument order, getter and call exceptions, and the original catch.
