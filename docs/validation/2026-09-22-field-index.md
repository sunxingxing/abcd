# Field Index Validation

Debug and Release CTest each passed 24/24; ASan/UBSan passed 18/18. New assertions
cover retained field slices/ownership/names/type indexes, absent values,
signed-LEB zero/one/minimum/maximum/negative-one bits, raw word values and
200/201/1024-field records. Existing malformed LEB/tag/owner/range tests remain.
The string-capacity test's budget includes retained FieldInfo storage so it
continues exercising string growth rather than failing earlier on fields.

This establishes structural field retention only. Field-name classification,
type resolution, wide-value loading, module-request/import/export tables,
bindings and JS/TS/ArkTS record source recovery are not yet implemented.
