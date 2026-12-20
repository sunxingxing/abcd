# Historical dynamic instruction profiles

## API 9 and 10 · ABC 9.0.0.0

OpenHarmony v3.2 and v4.0 both specify ABC `9.0.0.0`. Their public ISA
inventories have the same four prefix bytes and the same 294 encoded
instructions. The snapshots are `arkcompiler_runtime_core`
`f885d293dd7b0ebe6b81574dbb141f219c3c98ea` and
`447188c5d9335c9d3df89068f34500fad4751da8`, with `isa/isa.yaml` SHA-256
`e59ace9c4124c06c6b59ba7260a83d5a0ea1a2b75b47e4e20bfab758fd8ab945` and
`2b51246ed07a8f50c814608a3c05156f86ecd4eaec6dc2caf01920c01e31141e`.
The pinned v7 ISA still maps APIs 9 and 10 to this version and excludes
only `11.0.0.0` and `11.0.1.0` as incompatible. The installed es2abc emits
the `9.0.0.0` header for both API targets.
[v3.2 ISA](https://github.com/openharmony/arkcompiler_runtime_core/blob/f885d293dd7b0ebe6b81574dbb141f219c3c98ea/isa/isa.yaml)
· [v4.0 ISA](https://github.com/openharmony/arkcompiler_runtime_core/blob/447188c5d9335c9d3df89068f34500fad4751da8/isa/isa.yaml)

Comparing by encoded prefix, opcode and format shows that the v4.1 ISA is a
superset of both inventories. It adds 12 private-field, field-initializer and
Sendable encodings. After normalizing the later immediate type annotations,
the 294 historical encodings retain the same formats and operand signatures
in v7. The decoder also accepts one frontend compatibility encoding for this
header. The pinned frontend in `es2panda/compiler/base/literals.cpp`,
`Literals::GetTemplateObject`, uses `callruntime.definefieldbyvalue` for
the cooked and raw arrays even with `--target-api-version=9` or `10`.
This permits decoding current compiler output without implying that an old
runtime can execute that instruction. Other later additions remain excluded.
All admitted encodings use the same operand table, lowering and source proofs.

Two older schema annotations differ. v3.2 marks `poplexenv` as writing the
accumulator, but its interpreter updates only the frame's lexical environment,
like v4.0 and v7. The v3.2 and v4.0 ISAs omit the explicit throw exception tag
from `throw`; both historical interpreters forward the current accumulator
to the exception dispatcher, like v7. The historical C++ assembly handlers
and generated interpreter stubs agree on both effects. The remaining v7
property additions annotate inline-cache widths, register ranges, side effects
and conditional throws. The original handler comparison confirms the same argument and
starting-register fields for receiver calls, method/literal IDs and heritage
register for class creation, module slot for reads and stores, and async
object register and accumulator value for await. Both historical translators
use the directly encoded dynamic path above `OLD_VERSION` `0.0.0.2`.
[v3.2 interpreter](https://github.com/openharmony/arkcompiler_ets_runtime/blob/b5cacd1986e32350d72f3ef557575a30b8cf046b/ecmascript/interpreter/interpreter-inl.h)
· [v4.0 interpreter](https://github.com/openharmony/arkcompiler_ets_runtime/blob/7be427ca4b39d21c3a295c1860950d6dc499ad03/ecmascript/interpreter/interpreter-inl.h)
· [v3.2 assembly handlers](https://github.com/openharmony/arkcompiler_ets_runtime/blob/b5cacd1986e32350d72f3ef557575a30b8cf046b/ecmascript/interpreter/interpreter_assembly.cpp)
· [v4.0 assembly handlers](https://github.com/openharmony/arkcompiler_ets_runtime/blob/7be427ca4b39d21c3a295c1860950d6dc499ad03/ecmascript/interpreter/interpreter_assembly.cpp)
· [v3.2 translator](https://github.com/openharmony/arkcompiler_ets_runtime/blob/b5cacd1986e32350d72f3ef557575a30b8cf046b/ecmascript/jspandafile/panda_file_translator.cpp)
· [v4.0 translator](https://github.com/openharmony/arkcompiler_ets_runtime/blob/7be427ca4b39d21c3a295c1860950d6dc499ad03/ecmascript/jspandafile/panda_file_translator.cpp)

The decoder inventory test checks both historical subsets, including primary
and runtime encodings added at API 11. The compiled array/try differential
checks both API 9 and API 10, O0 and O2, and runs the recovered source against
the original JavaScript in Node. It covers receiver and exception identity,
effect order and array own-property behavior.

## API 11 · ABC 11.0.2.0

OpenHarmony v4.1 maps API 11 to ABC `11.0.2.0`. Its ISA snapshot is
`arkcompiler_runtime_core` commit `0bd49e3846601fc9ed673b7ef9e4c40187aeb73e`,
with `isa/isa.yaml` SHA-256
`ac05f98afe75e0d1cd7e03ed9c24eb17fa2d6f5d869586239ccf4cff978890ad`.
The linked interpreter snapshot is `arkcompiler_ets_runtime` commit
`cb6c54e13f2cb318ff77d8ab708a37eb3a7f913e`.
[ISA](https://github.com/openharmony/arkcompiler_runtime_core/blob/0bd49e3846601fc9ed673b7ef9e4c40187aeb73e/isa/isa.yaml)
· [Interpreter](https://github.com/openharmony/arkcompiler_ets_runtime/blob/cb6c54e13f2cb318ff77d8ab708a37eb3a7f913e/ecmascript/interpreter/interpreter-inl.h)

The v7 lock remains the semantic reference. To compare the two ISA inventories,
expand each instruction into its `(prefix byte, opcode byte, format)` entries,
including the groups without a namespace. Match by encoded bytes. Verify the
format, accumulator direction, inherited and instruction-level exception tags,
and operand signature. The v7 schema annotates immediate types which the v4.1
format already fixes. After normalizing those annotations, all 306 historical
encodings agree. The four prefix bytes agree. The pinned ISA adds 26 entries,
including named receiver calls, `definepropertybyname`, and additional runtime
forms. The decoder rejects these under `kDynamic1102` before lifting. It reuses
the existing operand table for the shared encodings. The decoder unit test
checks the inventory size and distinct primary, wide and runtime counterexamples.

Both runtimes use the newer dynamic method path above the same `OLD_VERSION`
cutoff. In the v4.1 translator, these versions use the encoded instructions
directly. The method translator uses the old opcode conversion path below that
cutoff. The dispatch checks confirm the same argument count and first register
for `callthisrange`, the same method and literal IDs, arity and heritage input
for `defineclasswithbuffer`, the same module slot for `ldexternalmodulevar`,
and the same register and accumulator inputs for `asyncfunctionawaituncaught`.
The container keeps the existing API 11 rules for literal arrays in the header
and for the region index tables. `11.0.0.0` and `11.0.1.0` retain their
incompatible header result.
[v4.1 translator](https://github.com/openharmony/arkcompiler_ets_runtime/blob/cb6c54e13f2cb318ff77d8ab708a37eb3a7f913e/ecmascript/jspandafile/panda_file_translator.cpp)
· [v7 reference lock](openharmony-v7.0-release.lock.json)

The API 11 differential test selects `--target-api-version=11` on `es2abc`
and checks the resulting ABC header before running the recovered source. The
tests cover O0/O2 control flow and array initialization in `try`, including
receiver identity, exception identity, coercion order and own-property behavior.
Targeted sample coverage and its verification limits are recorded in the
[source recovery status](../design/source-recovery/status.md).
