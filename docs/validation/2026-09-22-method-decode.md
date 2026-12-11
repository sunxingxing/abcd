# Method Encoding Validation

## Completed Compact-Layout Run

The follow-up at `9595858` reorders operand fields to remove alignment padding:
`InstructionOperand` is 16 bytes instead of 24 and `BodyInstruction` is 144
instead of 192 on the measured x86-64 build. The 64 MiB per-method budget and
1,000,000,000-byte process limit were not raised. A tight-budget regression
failed before the layout change and passed afterward.

This sequential validation tool retains only one method body at a time and has
no child workers. Its RSS result does not prove the memory behavior of the
future parallel source-decompilation service. That service must satisfy the
same aggregate process ceiling, including workers, caches, IR and output.
