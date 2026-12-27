#!/usr/bin/env bash
# Run as the non-root account that will publish releases. Never touches the Hub.
set -euo pipefail
cd "$(dirname "$0")"
test "$(id -u)" != 0
test "$(uname -m)" = x86_64
app=/opt/smartremote-updates
root=/srv/smartremote-updates
unit=smartremote-updates.service
archive=caddy_2.11.9_linux_amd64.tar.gz
echo "5b8cb7faf8726a2028ad96a66e54e6e81e8f361bc6175e5d22bbd997cc5177fb  $archive" | sha256sum -c -
if ! test -e "$app"; then
    test ! -e "$root" && test ! -e "/etc/systemd/system/$unit" || exit 1
    if ss -Hlt '( sport = :443 or sport = :80 )' | grep -q .; then
        echo 'A required port is in use.' >&2
        exit 1
    fi
    if getent passwd sr-updates >/dev/null; then exit 1; fi
    sudo useradd --system --user-group --home-dir /var/lib/smartremote-updates --no-create-home --shell /sbin/nologin sr-updates
    sudo install -d -m 755 "$app"
    sudo install -d -m 755 -o "$(id -un)" "$root" "$root/public"
    install -d -m 700 "$root/incoming"
else
    test -f "$app/Caddyfile"
    test -O "$root"
fi
tar -xzf "$archive" caddy LICENSE
./caddy validate --config ./Caddyfile --adapter caddyfile
sudo install -m 755 caddy "$app/caddy.next"
sudo mv -T "$app/caddy.next" "$app/caddy"
sudo install -m 644 LICENSE Caddyfile store.py "$app/"
sudo install -m 644 "$unit" /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable "$unit"
sudo systemctl restart "$unit"
sleep 2
systemctl is-active "$unit"
