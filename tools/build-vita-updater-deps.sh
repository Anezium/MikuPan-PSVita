#!/usr/bin/env bash
# Build the EU updater dependencies outside the source tree. No global SDK changes.
set -euo pipefail

export VITASDK="${VITASDK:-$HOME/vitasdk}"
export PATH="$VITASDK/bin:$PATH"
deps="${FFV_DEPS_DIR:-$HOME/vita-j0/fatal-frame/deps}"
out="${FFV_UPDATE_PREFIX:-$deps/vita-updater}"
mkdir -p "$out"
out="$(cd "$out" && pwd)"
tmp="$(mktemp -d "$out/.build.XXXXXXXX")"
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
fetch() {
    curl -fsSL --retry 2 --proto '=https' --proto-redir '=https' "$1" -o "$2"
    python3 - "$2" "$3" <<'PY'
import hashlib
from pathlib import Path
import sys
if hashlib.sha256(Path(sys.argv[1]).read_bytes()).hexdigest() != sys.argv[2]:
    raise SystemExit("Digest mismatch for " + sys.argv[1])
PY
}
snapshot="https://github.com/vitasdk/vitasdk-autobuild/releases/download/packages-2026.08-snapshot-20261213.87.1"
fetch "$snapshot/curl-mbedtls-8.23.0-1-vita.pkg.tar.xz" curl.tar.xz \
    dd425ab7dfdf57f3d791726ac2f571a3a5b6b43256c1a027051079c08c63b409
fetch "$snapshot/mbedtls-3.6.5-1-vita.pkg.tar.xz" mbedtls.tar.xz \
    f0340ba0eae36b2e8358ec033245e85ad442395fcffe3cf19dcc1a9551cfcf07
fetch https://libzip.org/download/libzip-1.11.4.tar.gz zip.tar.gz \
    82e9f2f2421f9d7c2466bbc3173cd09595a88ea37db0d559a9d0a2dc60dc722e

# Use the same hard-float curl and TLS pair, including their matching headers.
# Avoid the OpenSSL ABI mismatch between older VitaSDK curl and libzip packages.
for archive in curl.tar.xz mbedtls.tar.xz; do
    tar -xf "$archive" arm-vita-eabi
done
mkdir -p "$out/lib" "$out/include"
cp -R arm-vita-eabi/include/. "$out/include/"
cp arm-vita-eabi/lib/*.a "$out/lib/"

# VPKs use only stored/deflated files. Disable all optional crypto and codecs.
tar -xzf zip.tar.gz
cmake -S libzip-1.11.4 -B zip-build -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$out" \
    -DBUILD_SHARED_LIBS=OFF -DBUILD_TOOLS=OFF -DBUILD_REGRESS=OFF \
    -DBUILD_OSSFUZZ=OFF -DBUILD_EXAMPLES=OFF -DBUILD_DOC=OFF -DHAVE_ARC4RANDOM=OFF \
    -DENABLE_OPENSSL=OFF -DENABLE_GNUTLS=OFF -DENABLE_MBEDTLS=OFF \
    -DENABLE_COMMONCRYPTO=OFF -DENABLE_BZIP2=OFF -DENABLE_LZMA=OFF -DENABLE_ZSTD=OFF
cmake --build zip-build --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}" --target install
printf 'Vita updater dependencies ready in %s\n' "$out"
