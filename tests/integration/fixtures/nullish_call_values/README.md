# Shared-phi nullish Reference fixtures

`manifest.json` pins the compiler identity, exact commands and source/ABC hashes.
The engine receives only ABC. Source files are independent Node oracles.

- `optionalArgument`: saved member callee, optional method with an argument,
  then a retained-value nullish selection.
- `nestedNullish`: two saved member callees surrounding the same argument
  selection; the inner result is an eager operand of the outer call.

The two inputs here and the three optional/nullish inputs in
`joint_selection` publish at O0, O1 and default optimization.
`nullish_call_values_source_test` compares the emitted code with independent
Node oracles and checks receiver loss and logical-operator substitutions.
