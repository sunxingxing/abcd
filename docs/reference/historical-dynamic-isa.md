# Historical dynamic instruction profiles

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
incompatible header result. ABC `9.0.0.0` retains its separate source admission
decision.
[v4.1 translator](https://github.com/openharmony/arkcompiler_ets_runtime/blob/cb6c54e13f2cb318ff77d8ab708a37eb3a7f913e/ecmascript/jspandafile/panda_file_translator.cpp)
· [v7 reference lock](openharmony-v7.0-release.lock.json)

The API 11 differential test selects `--target-api-version=11` on `es2abc`
and checks the resulting ABC header before running the recovered source. The
tests cover O0/O2 control flow and array initialization in `try`, including
receiver identity, exception identity, coercion order and own-property behavior.
Targeted sample coverage and its verification limits are recorded in the
[source recovery status](../design/source-recovery/status.md).
