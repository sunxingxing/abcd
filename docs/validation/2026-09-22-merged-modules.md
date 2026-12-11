# Merged Module Validation

The tool follows merged-record publication by CommonJS/JSON field presence.
Records outside that runtime catalog do not count as checked. Strings are
validated one at a time, including request specifiers and import/export names.
String reads may repeat across entries; counts are not unique identities.
JSON content is checked only as a string, not parsed as JSON. Request-phase
payloads, package/npm metadata, binding resolution and behavior are not checked.

Debug and Release CTest each passed 27/27. The module CLI fixture verifies
merged discovery, an empty module table, static exclusion and nonzero failure
for an unsupported bundle. No production library changed in this integration;
the previous library ASan/UBSan result was 20/20, not rerun here.

Bundle discovery must use the pinned unmerged special-class rules. Do not treat an unresolved bundle as an empty module.
