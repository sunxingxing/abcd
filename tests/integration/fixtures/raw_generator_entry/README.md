# Raw generator entry fixtures

These authored JS fixtures were compiled with DevEco Studio's es2abc, targeting
API 24. The engine reads the ABC files. The test changes the function kind
from generator to NONE on a temporary copy and updates its file checksum.
The method template's ordinary class-buffer tag and all body instructions
retain their original bytes. A second mutation selects an out-of-range
register in the generator creation instruction.

Use `buffer` and `exception` with `LEVEL=0` and `parameter` with `LEVEL=2`.
`buffer` covers a recognized generator with no parameter initializer.
`parameter` reads a default property before generator creation. `exception`
retains a handler in the member body.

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
425c7498e3933bc13263f30ed6aa54b96fc8cc954c130241cdfd4f30a56c232b  parameter-O2.abc
```
