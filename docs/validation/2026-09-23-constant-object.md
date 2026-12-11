# Constant object loader validation (2026-09-23)

The pinned v7 ISA group has 18 zero-operand forms. The decoded-byte unit test
checks all forms and malformed operand counts. The `linear_body_test`,
`accumulator_flow_test`, `scalar_source_js_test`, `record_object_test` and
`record_object_js_test` verify admitted source behavior, including `ldthis`
receiver identity, `debugger` accumulator preservation and record output.
The six primitive loaders retain the existing scalar Node oracle. Full CTest:
146/146 passed.
