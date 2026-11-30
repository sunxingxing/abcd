# Private field runtime traces

Run `python3 tests/integration/ark_private_runtime.py` on macOS arm64 with
the DevEco SDK, clang, Node and the checked Ark headers available. The runner
links the DevEco previewer's `libark_jsruntime.dylib` through JSNApi and compiles
the authored `field.js` with es2abc at O0 and O2. It also recompiles a version
with an alpha-renamed private field, then compares its traces to the original.
Each Ark execution uses the interpreter and its own fresh VM. The script prints
the SDK version and both binary hashes.

The run with Previewer `26.0.0.105`, runtime SHA-256
`eba3ca34a209b8afe839fd80e72ee6604e351ca512fc2b83409aba349c288897` and es2abc
SHA-256 `4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`
found one own symbol with an undefined description. Ark's private `in` succeeds
on an ordinary descendant of a branded object, and a private write after
`Object.freeze` leaves the value unchanged. Node observes zero own symbols,
returns false for the descendant brand check, and updates the private value after a freeze.
The supplied binary represents the previewer SDK. The locked OpenHarmony
VM revision remains a separate runtime oracle.

On a checkout with the repository sample, add
`--queue samples/abc/dynamic/d5b949ccc77d1fd9fd02e5e1cad0507c.abc`.
This runs only the requested `&yocto-queue/index&1.2.2` module, which has zero
module requests. It obtains the default export and runs `queue.js` against it.
With a separately compiled equivalent merged module, pass its ABC to `--queue`
and its record name to `--record`. The trace checks initial symbol data and
descriptors, subclass `clear()` dispatch during construction, queue operations,
and the method/iterator prototypes of the ordinary methods that start generators.
The probe scripts are evaluation inputs and never reach the decompiler.
