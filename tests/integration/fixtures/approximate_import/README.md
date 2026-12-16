# Eager named imports with and without an encoded TDZ guard

The ABC files are compiled from the two scripts in this directory with the
DevEco Studio SDK es2abc 24.0.0.0 and merge_abc. Each source produces a record
using the following command, then both records are merged.

```sh
# Set opt to 0, 1 or 2. Build in a scratch copy of this directory.
for name in exporter reader; do
  es2abc --target-api-version=24 --module --merge-abc --opt-level="$opt" \
    --record-name="&approx_${name}&1.0.0" --source-file="$name.js" \
    --outputProto "$name.protoBin" "$name.js"
done
printf '%s\n' exporter.protoBin reader.protoBin > modules.list
merge_abc --input @modules.list --output "import-O$opt.abc" --outputFilePath .
```

| Fixture | SHA-256 |
| --- | --- |
| import-O0.abc | `a9eea09bed7d5931a6f52ecc3b6eefb5b50d33e2db620e9b867c4571778a8285` |
| import-O1.abc | `cd46a7ccf7adbe49cfc91d5ea8be51d4689b48b88d3b6cd5e69153ba031cb3e9` |
| import-O2.abc | `cd46a7ccf7adbe49cfc91d5ea8be51d4689b48b88d3b6cd5e69153ba031cb3e9` |

The test derives an unguarded ABC in a temporary directory. It replaces three
guards with no-ops and recalculates the checksum. One guarded read of the same
import remains as a control. The guarded and approximate exports must differ
only by the three annotations. The test exercises ordinary, try/catch and async
reads before exporter evaluation and after updates to the live binding.
