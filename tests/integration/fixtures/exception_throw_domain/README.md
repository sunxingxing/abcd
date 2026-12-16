# Exception throw-domain fixtures

`build.json` pins the DevEco es2abc binary, commands and source/ABC SHA-256s.
The suite checks O0, O1 and default compilation in both export modes.
The decompiler reads only the compiled inputs.

- `close` checks close-error priority and the user catch.
- `member` checks the same behavior in a class and exercises its other method.
- `loop` checks a break and the control proof for the matching compiled method.
- `handler` checks nested catches and rethrows. Mutations change throw behavior,
  catch ownership and the order of property reads.

The unit test separately asserts raw payload refinement on the close ABC.
