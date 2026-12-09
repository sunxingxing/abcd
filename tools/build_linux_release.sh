#!/usr/bin/env bash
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

test "$(getconf GNU_LIBC_VERSION)" = "glibc 2.34"
dnf install -y --setopt=install_weak_deps=False --enablerepo=crb \
  gcc-toolset-14-gcc-c++ cmake ninja-build make perl-core curl-minimal tar xz python3 \
  libyaml-devel "zlib-devel.$TARGET_ARCH" "zlib-static.$TARGET_ARCH" "${multilib[@]}"
export PATH="/opt/rh/gcc-toolset-14/root/usr/bin:$PATH"

deps=$(mktemp -d)
trap 'rm -rf "$deps"' EXIT
(
  cd "$deps"
  curl --fail --silent --show-error --location -O https://cache.ruby-lang.org/pub/ruby/3.2/ruby-3.2.3.tar.xz
  echo 'cfb231954b8c241043a538a4c682a1cca0b2016d835fee0b9e4a0be3cecad90639485ed51deda1446cb16edb387f10a2e188602d646ef9b008b57f27bd745071277c535f3b  ruby-3.2.3.tar.xz' | sha512sum --check
  tar -xf ruby-3.2.3.tar.xz
  cd ruby-3.2.3
  ./configure --prefix="$deps/ruby" --disable-install-doc --with-out-ext=openssl
  make -j3
  make install
)
(
  cd "$deps"
  curl --fail --silent --show-error --location -O https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz
  echo '809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03  openssl-3.5.10.tar.gz' | sha256sum --check
  tar -xf openssl-3.5.10.tar.gz
  cd openssl-3.5.10
  ./Configure "$openssl_target" --prefix="$deps/openssl" --libdir=lib no-shared no-tests
  make -j3 build_libs
  make install_dev
)

link_args=()
if [[ "$TARGET_ARCH" == i686 ]]; then
  link_args+=('-DCMAKE_CXX_STANDARD_LIBRARIES=-Wl,-Bstatic -latomic -Wl,-Bdynamic')
fi
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=g++ \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="$arch_flags" \
  -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc" \
  -DOPENSSL_USE_STATIC_LIBS=ON -DZLIB_USE_STATIC_LIBS=ON \
  -DOPENSSL_CRYPTO_LIBRARY="$deps/openssl/lib/libcrypto.a" \
  -DOPENSSL_INCLUDE_DIR="$deps/openssl/include" \
  -DZLIB_LIBRARY_RELEASE="$libdir/libz.a" \
  -DRuby_EXECUTABLE="$deps/ruby/bin/ruby" \
  -DABCD_ISA_ROOT="$PWD/dependencies/runtime-core/isa" \
  -DABCD_JSON_ROOT="$PWD/dependencies/json" "${link_args[@]}"
cmake --build build --target abc_structure abc_file_test record_pipeline_test record_failure_json_test --parallel 3
ctest --test-dir build --no-tests=error -R '^(abc_file|record_pipeline|record_failure_json|abcd_cli)_test$' --output-on-failure
cmake --install build --prefix stage --strip
readelf -h stage/bin/abcd | tee build/elf-header.txt
grep -Eq "Class:[[:space:]]+$ELF_CLASS$" build/elf-header.txt
grep -Eq "Machine:[[:space:]]+$ELF_MACHINE$" build/elf-header.txt
python3 tools/verify_linux_release.py stage/bin/abcd
stage/bin/abcd decompile tests/fixtures/isa/completion_ports/ports-O0.abc -o smoke-output -j 8 --debug-artifacts
test -s smoke-output/manifest.json
tar -czf "stage/$ARTIFACT.tar.gz" -C stage/bin abcd
