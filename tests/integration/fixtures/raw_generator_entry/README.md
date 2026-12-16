# Raw generator entry fixtures

These authored JS fixtures were compiled with DevEco Studio's es2abc, targeting
API 24. The engine reads the ABC files. The test changes the function kind
from generator to NONE on a temporary copy and updates its file checksum.
The method template's ordinary class-buffer tag and all body instructions
retain their original bytes. A second mutation selects an out-of-range
register in the generator creation instruction.

Use `buffer`, `exception`, `frame`, and `home` with `LEVEL=0` and `parameter` with `LEVEL=2`.
`buffer` covers a recognized generator with no parameter initializer.
`parameter` reads a default property before generator creation. `exception`
retains a handler in the member body. `frame` returns without yielding and
observes a receiver, an entry argument, and a global that conflicts with the
first candidate for the private receiver's name. `home` reads through `super`.
The raw form retains a typed omission until the private generator can preserve
that home-object reference.

Compile `queue` with both `LEVEL=0` and `LEVEL=2`. This fixture retains its
original method kinds and bytecode. O2 uses the not-THROW edge to resume at the
loop header in both the generator expression and the generator method. O0
falls through to the loop transfer after the protocol. The exported source
must agree byte-for-byte across the two builds and match the authored class's
callback and completion traces.

```sh
/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc \
  --module --merge-abc --extension=js --target-api-version=24 \
  --opt-level=LEVEL --record-name=NAME --source-file=NAME.js \
  --output tests/integration/fixtures/raw_generator_entry/NAME-OLEVEL.abc \
  tests/integration/fixtures/raw_generator_entry/NAME.js
```

SHA-256:

```text
e1c5fb5defeea0bd10d2d6b6e9911481858ecc1727eb9e364f40e566178f036b  buffer-O0.abc
943707379d7f8c3b62073e5e12ae2d209bb9bbe585ad8bd5dee679371af3e58c  exception-O0.abc
425c7498e3933bc13263f30ed6aa54b96fc8cc954c130241cdfd4f30a56c232b  parameter-O1.abc
425c7498e3933bc13263f30ed6aa54b96fc8cc954c130241cdfd4f30a56c232b  parameter-O2.abc
9d33c124c291232558081a12b7d01616b20baa54119870bb14358e4c29fb75d6  frame-O0.abc
a4e10a5ceb987c5588e9407d7dad5ccbdbc385abd977417271f53483ef54df1c  home-O0.abc
ffbe38109077fdf9be6101582c89a02e6398f48b3c497df223d618cca7564796  queue-O0.abc
9ad563274c88aa02f1756170378177a344270878d40e2aa19e8c9da43779cb5a  queue-O1.abc
9ad563274c88aa02f1756170378177a344270878d40e2aa19e8c9da43779cb5a  queue-O2.abc
```
