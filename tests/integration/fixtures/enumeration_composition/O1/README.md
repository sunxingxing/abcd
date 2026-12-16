Build from the repository root with the es2abc binary and SHA-256 recorded
in [the compiler manifest](../../for_of_cells/manifest.json). Preserve the
basename because the compiler uses it for record identity.

```sh
dir=tests/integration/fixtures/enumeration_composition
for name in main local_transfer decision set_equal; do
  es2abc --module --merge-abc --opt-level=1 --output="$dir/O1/$name.abc" "$dir/$name.js"
done
```
