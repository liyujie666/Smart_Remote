#!/usr/bin/env bash
# Run under Linux (or WSL) with the Linux NDK. Only static libssl/libcrypto and
# public headers are exported. No binaries or build configuration come from Qt.
set -euo pipefail
: "${ANDROID_NDK_ROOT:?Set ANDROID_NDK_ROOT to a Linux NDK}"
export PATH="$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH"
archive=openssl-3.5.10.tar.gz
sha=809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03
out="$(realpath -m "${1:?Usage: build-openssl.sh output-directory [source-archive]}")"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
if [[ -n "${2:-}" ]]; then
    cp "$2" "$work/$archive"
else
    curl --fail --location --retry 3 "https://github.com/openssl/openssl/releases/download/openssl-3.5.10/$archive" -o "$work/$archive"
fi
cd "$work"
echo "$sha  $archive" | sha256sum --check -
tar -xzf "$archive"
for abi in arm64-v8a x86_64; do
    arch=arm64
    if [[ "$abi" == x86_64 ]]; then arch=x86_64; fi
    mkdir "$abi"
    cd "$abi"
    ../openssl-3.5.10/Configure "android-$arch" -D__ANDROID_API__=26 -fPIC no-shared no-tests no-module no-engine no-dso no-apps no-docs --prefix="$work/install/$abi" --libdir=lib
    make -s -j"${JOBS:-6}" build_libs
    make -s install_dev
    mkdir -p "$out/$abi/lib"
    cp -R "$work/install/$abi/include" "$out/$abi/"
    cp libssl.a libcrypto.a "$out/$abi/lib/"
    cd ..
done
cp openssl-3.5.10/LICENSE.txt "$out/"
