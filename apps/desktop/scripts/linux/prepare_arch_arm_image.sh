#!/usr/bin/env bash
# Import the project's official, signed AArch64 rootfs as a disposable image.
set -euo pipefail
[[ "$(uname -m)" == aarch64 ]]
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
export GNUPGHOME="$work/gnupg"
install -d -m 0700 "$GNUPGHOME"
fingerprint=68B3537F39A313B3E574D06777193F152BDBE6A6
fetch=(curl --fail --silent --show-error --location --proto '=https' --proto-redir '=https' --retry 2 --connect-timeout 15 --max-time 240)
"${fetch[@]}" "https://keyserver.ubuntu.com/pks/lookup?op=get&search=0x${fingerprint}" -o "$work/release-key.asc"
gpg --batch --import "$work/release-key.asc"
gpg --batch --export "$fingerprint" > "$work/trusted.gpg"
test -s "$work/trusted.gpg"

archive=ArchLinuxARM-aarch64-latest.tar.gz
verified=false
# Mirrors are from the Arch Linux ARM project. Verify each same-mirror pair
# before importing; never fall back to an unsigned image or a different key.
for mirror in https://ca.us.mirror.archlinuxarm.org https://de3.mirror.archlinuxarm.org https://os.archlinuxarm.org; do
    if "${fetch[@]}" "$mirror/os/$archive.sig" -o "$work/rootfs.sig" &&
        "${fetch[@]}" "$mirror/os/$archive" -o "$work/rootfs.tar.gz" &&
        gpgv --keyring "$work/trusted.gpg" "$work/rootfs.sig" "$work/rootfs.tar.gz"; then
        verified=true
        break
    fi
done
if [[ "$verified" != true ]]; then
    echo 'Could not obtain a verified Arch Linux ARM root filesystem.' >&2
    exit 1
fi
sha256sum "$work/rootfs.tar.gz"
docker import --platform linux/arm64 "$work/rootfs.tar.gz" crossdesk-arch-arm-ci:local
