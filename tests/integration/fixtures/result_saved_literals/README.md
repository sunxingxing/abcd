# Literal arguments with successful-Commit catch state

`calls.js` is the source oracle. The exporter receives only the compiled ABC.
The fixture manifest records the compiler and input hashes. Regenerate from
this directory with the pinned DevEco dynamic compiler.

```sh
compiler=/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc
for opt in 0 1 2; do
  "$compiler" --module --merge-abc --record-name=result_saved_literals \
    --source-file=calls.js --target-api-version=18 --opt-level="$opt" \
    --output "calls-o$opt.abc" calls.js
done
```

Both methods evaluate an object literal between the getter and the assignment
that updates the catch-visible state. `nestedArray` combines the object
argument with array construction and two calls. The regression checks receiver
identity, getter and argument order, replacement of the method during argument
evaluation, own property descriptors, exception identity, and the saved value
when execution throws before or after the assignment.
