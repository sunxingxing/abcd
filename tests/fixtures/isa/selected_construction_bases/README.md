# Object construction in selected array elements

The SDK stages ordinary and conditional field definitions in each selected
array. O0 and O2 exercise the same ownership proof with the array as a call
argument and as a field of another argument. Only the selected array's fields
run. The member lookup precedes argument evaluation, and the original callee
and receiver survive a mutation during argument evaluation.

The `expose` case observes the object before its conditional field is written.
Its identity and incomplete field set are observable at the call, and both
result elements must retain that identity after the write.
