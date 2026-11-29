# Sendable class field typed with a local class name

Compiled once to dynamic ABC for `sendable_type_reference.mjs`
(docs/design/source-recovery/sendable-shared.md). Provenance: DevEco Studio's
bundled es2abc (`--bc-version` 24.0.0.0, SHA-256
`4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`), command in
`build.json`, run from this directory.

| Fixture | What it pins | Expected |
|---|---|---|
| `chain` | A Sendable class whose static field `head` and instance field `tail` are typed with the class's own name, beside a `number` field | complete as ArkTS: both fields spelled `ESObject`; the output recompiles to the same class literal (field masks 8, 1, 8 and their placements) and runs as the original class under Node |

`chain.ts` uses the directives the compiler emits for ArkTS `@Sendable`
(`"use shared";` in the module, `"use sendable";` in the constructor); a plain
decorator in this mode compiles to an ordinary class.

The pinned frontend's `ClassDefinition::AddFieldTypeForTypeReference` maps a
type name bound in the class's own scope to `TS_TYPE_REF`, and so does
`ESObject`; a module-level, imported or qualified name becomes GENERIC. The
literal keeps only the mask, so the class's own name is the one spelling the
mask cannot confirm: the output says `ESObject`, which accepts what the runtime
stores in the field.

| File | SHA-256 |
|---|---|
| `chain.ts` | `18bd9f5d9fff815aa660ea0b5cb15d1dddfb0696d202faade3bceed7a4c10f59` |
| `chain.abc` | `c6d474d03d7e1c7e51910451fe3ea0ee31e6788920373085b46cc396a583b421` |
