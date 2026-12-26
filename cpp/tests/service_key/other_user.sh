#!/bin/sh
# 出来上がった portus-service-key を、本物の別の利用者と、許可を持てない場所 (FAT) で試す。
# sudo を使うため、GitHub Actions の外では何もしない。
#   sh cpp/tests/service_key/other_user.sh <portus-service-key>
set -eu
[ "${GITHUB_ACTIONS:-}" = true ] || { echo "runs only on GitHub Actions" >&2; exit 1; }
tool=$1
work=$(mktemp -d)
trap 'sudo umount "$work/fat" 2>/dev/null || true; rm -rf "$work"' EXIT
chmod 755 "$work"

echo usual > "$work/usual.txt"
"$tool" "$work/service.pem" > "$work/shown.txt"
grep -q 'BEGIN PUBLIC KEY' "$work/shown.txt"
if grep -q 'PRIVATE' "$work/shown.txt"; then echo "the private key was shown" >&2; exit 1; fi
sudo -u nobody cat "$work/usual.txt" > /dev/null
if sudo -u nobody cat "$work/service.pem" > /dev/null 2>&1; then echo "another user read the key" >&2; exit 1; fi

before=$(sha256sum "$work/service.pem")
if "$tool" "$work/service.pem" > /dev/null 2>&1; then echo "an existing key was replaced" >&2; exit 1; fi
[ "$before" = "$(sha256sum "$work/service.pem")" ]

mkdir "$work/fat"
truncate -s 8M "$work/fat.img"
mkfs.vfat "$work/fat.img" > /dev/null
sudo mount -o "loop,uid=$(id -u)" "$work/fat.img" "$work/fat"
if "$tool" "$work/fat/service.pem"; then echo "a key was put where it can not be private" >&2; exit 1; fi
[ ! -e "$work/fat/service.pem" ]
echo "ok"
