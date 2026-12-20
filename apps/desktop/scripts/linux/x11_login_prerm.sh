#!/bin/sh
set -e
[ "$1" = remove ] || exit 0
/usr/lib/crossdesk/crossdesk-x11-autostart uninstall
for account in lightdm gdm Debian-gdm sddm; do
    unit="crossdesk-x11-login@$account.service"
    if [ -d /run/systemd/system ]; then systemctl stop "$unit"; fi
    if command -v systemctl >/dev/null && systemctl is-enabled --quiet "$unit"; then
        systemctl disable "$unit"
    fi
done
