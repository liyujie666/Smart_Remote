#!/usr/bin/env bash
# Build on Ubuntu x86-64 with the official Qt gcc_64 kit, not on the small VM.
set -euo pipefail
if [[ $(uname -sm) != "Linux x86_64" || $# -ne 3 ]]; then
    echo "Usage: bash build.sh QT_GCC_64 BUILD_DIR OUTPUT_DIR (Linux x86-64)" >&2
    exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
src=$(cd -- "$here/../.." && pwd -P)
qt=$(realpath "$1")
mkdir -p -- "$2" "$3"
build=$(realpath "$2")
out=$(realpath "$3")
export LD_LIBRARY_PATH="$qt/lib"
cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PREFIX_PATH="$qt" -DRELAY_ONLY=ON -DBUILD_TESTING=ON
cmake --build "$build" --parallel 3
ctest --test-dir "$build" --output-on-failure

stage=$(mktemp -d "$build/package.XXXXXXXX")
root=$stage/SmartRemoteRelay
cmake --install "$build" --prefix "$root" --strip
mkdir -p "$root"/{lib,plugins/tls,plugins/sqldrivers,licenses}
install -m 755 "$here/run" "$root/"
install -m 644 "$here/hub.env" "$here/smartremote-hub.service" "$root/"
install -m 644 "$here/THIRD_PARTY.md" "$root/"
install -m 644 "$src/docs/cloud.md" "$root/README.md"
install -m 644 "$src/deploy/feedback.py" "$root/"
install -m 644 "$qt/plugins/tls/libqopensslbackend.so" "$root/plugins/tls/"
install -m 644 "$qt/plugins/sqldrivers/libqsqlite.so" "$root/plugins/sqldrivers/"
printf '[Paths]\nPrefix=..\nPlugins=plugins\n' > "$root/bin/qt.conf"

# ldd is only run on the locally built executable and the two trusted Qt plugins.
# Qt loads OpenSSL dynamically. Explicitly include libssl from libcrypto's package.
ldd "$root/bin/SmartRemoteRelay" "$root"/plugins/*/*.so > "$stage/deps"
if grep -q 'not found' "$stage/deps"; then cat "$stage/deps" >&2; exit 1; fi
crypto=$(awk '$1=="libcrypto.so.3" {print $3; exit}' "$stage/deps")
test -n "$crypto"
ssl=$(dirname "$crypto")/libssl.so.3
ldd "$ssl" >> "$stage/deps"
printf 'libssl.so.3 => %s\n' "$ssl" >> "$stage/deps"
loader=$(awk '/^[[:space:]]*\/.*ld-linux-x86-64.so.2 / {print $1; exit}' "$stage/deps")
install -m 755 "$loader" "$root/bin/ld-linux-x86-64.so.2"
while read -r soname file; do
    install -m 644 "$file" "$root/lib/$soname"
done < <(awk '$2=="=>" && $3 ~ /^\// {print $1, $3}' "$stage/deps" | sort -u)
for license in LGPL-3 GPL-3 LGPL-2.1 Apache-2.0; do
    install -m 644 "/usr/share/common-licenses/$license" "$root/licenses/"
done
if [[ -f "$root/lib/libicuuc.so.73" ]]; then
    install -m 644 "$here/icu-73.2-LICENSE.txt" "$root/licenses/"
fi
for pkg in libc6 libssl3 libgcc-s1 libstdc++6 libglib2.0-0 libpcre3 libkrb5-3 \
           libcom-err2 libkeyutils1 zlib1g libzstd1; do
    if [[ -r /usr/share/doc/$pkg/copyright ]]; then
        install -m 644 "/usr/share/doc/$pkg/copyright" "$root/licenses/$pkg.txt"
        dpkg-query -W "$pkg" >> "$root/licenses/packages.txt"
    fi
done

# Test the installed tree and its entry point without Qt or build paths.
env -i PATH=/usr/bin:/bin LANG=C.UTF-8 python3 "$src/tests/hub_migration.py" "$root/run"
(
    cd "$root"
    find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS
)
archive=SmartRemoteRelay-Linux-x86_64.tar.gz
tar -C "$stage" -czf "$out/$archive" SmartRemoteRelay
(cd "$out" && sha256sum "$archive" | tee "$archive.sha256")
echo "Verified Linux package: $out/$archive"
