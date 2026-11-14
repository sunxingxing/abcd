# Static initializer data buffers

The `Flags` class and each newly created `Fresh` class retain a self environment
through their static `read` methods. Their initializer buffers contain only
primitive values. Before the fix, source-default refused with
ClassSelfOrderError::kObservation in method 525. Four pinned inputs (normal and
user-try phased entry, each default/O0) must now emit complete source. The engine
receives only ABC; these sources are independent validation inputs.

The Node differential checks values, key order, static property descriptors,
self identity and fresh per-class object identity, including mutation isolation.
The `Held` fixture has a buffered method. It retains the exact observation refusal;
a future successful recovery must pass its source differential as well.

`class_self_data_buffer_test` exercises the normal occurrence proof directly:
missing constants and a wrong method owner fail; exact work succeeds and one less
fails. Existing object_buffer_test covers typed method/accessor rejection,
200/201/400/800 scaling and resource/work boundaries in the shared decoder.
This is source and Node evidence, not Ark execution or full-big acceptance.
