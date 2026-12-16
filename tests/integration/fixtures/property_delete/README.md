# Round 50 property_delete

Sources in this directory are independent Node evaluation oracles, never engine inputs.
DELOBJPROP (0xc2); the phased instruction has a real handler. Strict delete checks values, exception constructors and full traces. Proxy get traps and accessors must not run; delete traps and ToPropertyKey do run. The array-return variant also checks observable execution.

Compiler: DevEco es2abc, SHA-256 `4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`.

```sh
ES2ABC=/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc
"$ES2ABC" --module --merge-abc --opt-level=0 --record-name=normal --source-file=normal.js --output normal.abc normal.js
"$ES2ABC" --module --merge-abc --opt-level=0 --record-name=phased --source-file=phased.js --output phased.abc phased.js
```

The integration test asserts the target instruction and exceptional dispatch before comparing Node executions. Both flags are checked. Exception constructor and full observable traces are compared; message/stack text is not. There is no finally-throw source-oracle claim. The tests do not execute the pinned Ark VM.

SHA-256:

- `normal.abc`: `6e1c152acb0db3b551c28655f65fd930b09e91c1a4df094dc66494bc749e5753`
- `phased.abc`: `ecccd37b99b155bc71b1f43c4c5c12cdbc3fe07dead4f15451185a72254c83f5`
- `phased_array.abc`: `d0081a07b358ed96af9212249514540f4e6995907a0a5104c3eeca316fbf7401`

`phased_array.abc` uses the same command with `--record-name=phased --source-file=phased.js`; its source was the earlier array-return version of `phased.js`. Both compilation levels must recover the array result.

Rebuild O1 inputs from the repository root with the pinned SDK.

```sh
ES2ABC=/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc
"$ES2ABC" --module --merge-abc --opt-level=1 --record-name=normal --source-file=normal.js --output=tests/integration/fixtures/property_delete/normal-O1.abc tests/integration/fixtures/property_delete/normal.js
"$ES2ABC" --module --merge-abc --opt-level=1 --record-name=phased --source-file=phased.js --output=tests/integration/fixtures/property_delete/phased-O1.abc tests/integration/fixtures/property_delete/phased.js
"$ES2ABC" --module --merge-abc --opt-level=1 --record-name=phased --source-file=phased.js --output=tests/integration/fixtures/property_delete/phased_array-O1.abc tests/integration/fixtures/property_delete/phased_array.js
```

SHA-256

- `normal-O1.abc` bca004bfd4df4e61a9ceb2db7b40214c37676e3b5a5291b74b3c92b8e7046d40
- `phased-O1.abc` 8c0743a7a603e8f4512e5358a51e483c43c154dd81990206345136bddc69055b
- `phased_array-O1.abc` e77924fa3e08ad6f3b556d644b99bb2fab037ad19d492ef2dc0a32bffb69c8bf
