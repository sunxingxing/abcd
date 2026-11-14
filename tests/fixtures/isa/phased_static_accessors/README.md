# Phased static accessors and initialization

Both module entry and `make` contain a user try/catch, preserving the phased
source route. Getter/setter closures reference the class, and static fields
initialize a fresh data object. The compiler also reads the class prototype
before installing static accessors. Default and O0 differ in pure register
copies of that unused read. Four pinned ABC/source pairs cover current and API12
profiles; every one must emit complete source and pass the independent Node
checks. No allowed-refusal entry is used.

The oracle checks initial state, getter/setter behavior, property attributes,
immutable prototype identity, class binding versus dynamic receiver, replacement
identity, and independent fresh classes. It never supplies source to the engine.

An isolated comparison using the pre-fix projection implementation from
3ddadad7 refuses both default and O0 with ClassInitializerError::kFlow. Removing
only the normal-graph restriction recovers default but still rejects O0. Both
succeed when the existing observation census, rather than direct first_use,
determines whether the copied prototype value is observed. Original effect
ordering, source prototype-key validation and early-escape checks remain.
This is Node/source evidence, not Ark/device execution.
