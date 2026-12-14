#!/usr/bin/env bash
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail

case "$TARGET_ARCH" in
  i686)
    arch_flags=-m32
    openssl_target=linux-x86
    libdir=/usr/lib
    multilib=(glibc-devel.i686 libstdc++-devel.i686 gcc-toolset-14-libstdc++-devel.i686
      gcc-toolset-14-libatomic-devel.i686)
    ;;
  aarch64)
    arch_flags=
    openssl_target=linux-aarch64
    libdir=/usr/lib64
    multilib=()
    ;;
  *)
    echo "Unsupported Linux release architecture: $TARGET_ARCH" >&2
    exit 1
    ;;
esac

test "$(getconf GNU_LIBC_VERSION)" = "glibc 2.28"
dnf install -y --setopt=install_weak_deps=False --enablerepo=powertools \
  git-core clang llvm lld "compiler-rt.$TARGET_ARCH" gcc-toolset-14-gcc-c++ cmake ninja-build make perl-core curl tar xz python3.11 \
  libyaml-devel "zlib-devel.$TARGET_ARCH" "zlib-static.$TARGET_ARCH" "${multilib[@]}"
export PATH="/opt/rh/gcc-toolset-14/root/usr/bin:$PATH"
# The runner owns this checkout, while CMake runs as root in the container.
git config --global --add safe.directory "$PWD"

# Use the same install prefix across jobs. Ruby embeds it in its load path.
deps="$PWD/.ci-cache/deps"
mkdir -p "$deps"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
if [[ ! -x "$deps/ruby/bin/ruby" ]]; then
  (
    cd "$work"
    curl --fail --silent --show-error --location -O https://cache.ruby-lang.org/pub/ruby/3.2/ruby-3.2.3.tar.xz
    echo 'cfb231954b8c241043a538a4c682a1cca0b2016d835fee0b9e4a0be3ceba476b  ruby-3.2.3.tar.xz' | sha256sum --check
    tar -xf ruby-3.2.3.tar.xz
    cd ruby-3.2.3
    ./configure --prefix="$deps/ruby" --disable-install-doc --with-out-ext=openssl
    make -j3
    make install
  )
fi
if [[ ! -s "$deps/openssl/lib/libcrypto.a" || ! -s "$deps/openssl/include/openssl/crypto.h" ]]; then
  (
    cd "$work"
    curl --fail --silent --show-error --location -O https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz
    echo '809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03  openssl-3.5.10.tar.gz' | sha256sum --check
    tar -xf openssl-3.5.10.tar.gz
    cd openssl-3.5.10
    ./Configure "$openssl_target" --prefix="$deps/openssl" --libdir=lib no-shared no-tests
    make -j3 build_libs
    make install_dev
  )
fi

link_args=()
# Use the same ThinLTO pipeline during training and publication. The link
# cache is job-local and shared by the CLI and tests, never across releases.
link_flags="-static-libstdc++ -static-libgcc -fuse-ld=lld -Wl,--thinlto-jobs=3 -Wl,--thinlto-cache-dir=$PWD/build/thin-cache"
if [[ "$TARGET_ARCH" == i686 ]]; then
  atomic_archive=$(rpm -ql gcc-toolset-14-libatomic-devel.i686 | grep '/libatomic\.a$')
  test -f "$atomic_archive"
  cxx_archive=$(rpm -ql gcc-toolset-14-libstdc++-devel.i686 | grep '/libstdc++\.a$')
  test -f "$cxx_archive"
  cxx_config=$(rpm -ql gcc-toolset-14-libstdc++-devel.i686 |
    grep '/i686-redhat-linux/bits/c++config\.h$')
  test -f "$cxx_config"
  arch_flags+=" -isystem $(dirname "$(dirname "$cxx_config")")"
  link_flags+=" -L$(dirname "$cxx_archive")"
  link_args+=("-DCMAKE_CXX_STANDARD_LIBRARIES=$atomic_archive")
fi
# Keep Clang as the release compiler and select the target's static C++ runtime.
gcc_install_dir=$(dirname "$(g++ -print-libgcc-file-name)")
export SCCACHE_DIR="$PWD/.ci-cache/objects" SCCACHE_CACHE_SIZE=512M
export PATH="$PWD/.ci-tools:$PATH"
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER_LAUNCHER=sccache -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=Release -DABCD_PGO=GENERATE -DCMAKE_CXX_FLAGS="--gcc-install-dir=$gcc_install_dir $arch_flags -flto=thin" \
  -DCMAKE_AR="$(command -v llvm-ar)" -DCMAKE_RANLIB="$(command -v llvm-ranlib)" \
  -DCMAKE_JOB_POOLS=release_links=1 -DCMAKE_JOB_POOL_LINK=release_links \
  -DCMAKE_EXE_LINKER_FLAGS="$link_flags" \
  -DOPENSSL_USE_STATIC_LIBS=ON -DZLIB_USE_STATIC_LIBS=ON \
  -DOPENSSL_CRYPTO_LIBRARY="$deps/openssl/lib/libcrypto.a" \
  -DOPENSSL_INCLUDE_DIR="$deps/openssl/include" \
  -DZLIB_LIBRARY_RELEASE="$libdir/libz.a" \
  -DPython3_EXECUTABLE=/usr/bin/python3.11 \
  -DRuby_EXECUTABLE="$deps/ruby/bin/ruby" \
  -DABCD_ISA_ROOT="$PWD/dependencies/runtime-core/isa" \
  -DABCD_JSON_ROOT="$PWD/dependencies/json" "${link_args[@]}"
# Train the actual target binary. The final compile reads a fresh IR profile
# from this job only, never a cached profile from another target or revision.
cmake --build build --target abc_structure --parallel 3
mkdir "$work/profiles"
LLVM_PROFILE_FILE="$work/profiles/%m.profraw" python3.11 tests/tools/release_pgo.py train build/abcd build/pgo.json
llvm-profdata merge -o build/abcd.profdata "$work"/profiles/*.profraw
llvm-profdata show build/abcd.profdata
cmake -S . -B build -DABCD_PGO=USE
cmake --build build --target abc_structure abc_file_test record_pipeline_test record_failure_json_test export_directory_test --parallel 3
sccache --show-stats
sccache --stop-server
ctest --test-dir build --no-tests=error -R '^(abc_file|record_pipeline|record_failure_json|export_directory|abcd_cli)_test$' --output-on-failure
cmake --install build --prefix stage --strip
python3.11 tests/tools/release_pgo.py verify stage/bin/abcd build/pgo.json
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' build/CMakeCache.txt)
test -n "$version"
test "$(stage/bin/abcd --version)" = "abcd $version ($(git rev-parse --short=12 HEAD))"
readelf -h stage/bin/abcd | tee build/elf-header.txt
grep -Eq "Class:[[:space:]]+$ELF_CLASS$" build/elf-header.txt
grep -Eq "Machine:[[:space:]]+$ELF_MACHINE$" build/elf-header.txt
python3.11 tools/verify_linux_release.py stage/bin/abcd
stage/bin/abcd decompile tests/fixtures/isa/completion_ports/ports-O0.abc -o smoke-output -j 8 --debug-artifacts
test -s smoke-output/manifest.json
tar -czf "stage/$ARTIFACT-$version.tar.gz" -C stage/bin abcd -C .. LICENSE NOTICE licenses
