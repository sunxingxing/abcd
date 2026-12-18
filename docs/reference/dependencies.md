# Dependency Baseline

## Windows CLI allocation

The static Windows release enables `ABCD_WIN32_MIMALLOC`. CMake pins the
[mimalloc 3.7.2](https://github.com/microsoft/mimalloc/tree/v3.7.2) source
archive by SHA-256 in `cmake/WindowsAllocator.cmake`. Its MIT license is
installed as `licenses/mimalloc-MIT.txt`. Only the executable overrides
C++ allocation. Compile the allocator as C++ to preserve throwing new,
and keep C allocation and library APIs unchanged. Offline builds can set
`FETCHCONTENT_SOURCE_DIR_ABCD_MIMALLOC` to the verified source directory.

MSVC Release builds use the standard speed optimizations and disable detailed
allocator statistics and allocator sampling. Both CLI PGO phases include the
heap in link-time optimization. The portable Windows x64 package keeps the
default instruction set. For a deployment known to support AVX2, configure
`-DABCD_MIMALLOC_AVX2=ON` in a separate build directory before training.
This applies the upstream x64 architecture optimization to the heap only.
The allocator boundary uses accurate C++ feature detection for aligned new
and allows exceptions across the C linkage of the throwing allocation API.
Rebuild and retrain when changing the allocator or architecture flags.

## Release build cache

- [Mozilla sccache v0.21.0](https://github.com/mozilla/sccache/releases/tag/v0.21.0)
  is an Apache-2.0 CI build tool. Update the version and all three upstream
  archive digests in `tools/install_sccache.py` together. The host launcher
  runs under Ninja and is absent from the product.
- GitHub Actions caches each target's local object store by launcher pin and
  revision. Prefix restoration seeds the next commit. The compiler cache
  checks individual inputs, flags and compiler identity. Windows embeds debug
  information with `/Z7`. The local cache caps are 512 MiB per Linux target
  and 1 GiB for Windows. Every run links, checks the revision and tests.
- Linux installs host Ruby and target OpenSSL under the same container path
  across runs. Changes to the release script or workflow invalidate those
  installs. Windows vcpkg validates package ABI keys after restoration.
  CMake still checks the ISA and JSON pins on cache hits.

## OpenHarmony ISA Generator

- Reference: runtime_core `3e147bb76e0b622cc2e4399ef954b030c0639691`,
  OpenHarmony-v7.0-Release, Apache-2.0.
- Inputs: `isa/isa.yaml`, `isa/isapi.rb`, `isa/gen.rb`; SHA-256 identities are
  enforced at configure time and before build-time generation by
  `cmake/IsaDependency.cmake`. No runtime dependency on Ruby.
- Host Ruby 3.2.3 is pinned for reproducible generation of opcode, operand,
  transfer and test-inventory tables. Generated files stay in the build tree.
- The upstream generator uses deprecated positional `ERB.new` arguments and
  emits Ruby warnings. Reference files are not patched to hide those warnings.
- Project templates interpret upstream identifiers at this generation boundary;
  production decoding and control flow use typed opcodes and fields only.

## nlohmann/json

- Local source: `/home/rabbit/arkruntime/third_party/json`.
- Git commit: `82f689380591b58b99578e6744a4f5afd2162084`, part of the pinned
  OpenHarmony-v7.0-Release reference checkout.
- Header: `single_include/nlohmann/json.hpp`.
- SHA-256: `aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63`.
- License: MIT, upstream `LICENSE.MIT`, copyright Niels Lohmann 2013-2025.
- Purpose: structured corpus manifest serialization only. JSON strings must not
  replace typed classification, profile, error, or evidence records in the engine.
- Build must verify the header digest, not silently accept another local version.
  The source path may be configured; network fetching is not needed here.

## OpenSSL

- SHA-256 through the EVP API, supplied by the system OpenSSL 3 development package.
- Observed build environment: OpenSSL 3.0.13, 30 Jan 2024.
- License: Apache-2.0 for OpenSSL 3. Keep using system security-maintained packages
  rather than vendoring or freezing an old binary. Record the actual linked
  version in build/validation evidence. EVP calls must check return statuses.
- Hash incrementally in bounded buffers. This avoids both a custom cryptographic
  implementation and whole-file allocation for the multi-gigabyte corpus.

## zlib

- System zlib supplies incremental Adler32, the checksum specified by ABC.
- Seed 1; process bytes from offset 12 through EOF, excluding magic/checksum.
- License: zlib license. CMake records the discovered package version in its
  configure output. Checksum correctness tests use an independent bounded oracle.
