#!/usr/bin/env bash
# Run once per package in a clean native Arch container. Never install on the runner host.
set -euo pipefail
export LC_ALL=C

if [[ $# != 4 ]]; then
    echo "Usage: $0 <crossdesk|crossdesk-virtual-desktop-xfce> <package-file> <x86_64|aarch64> <keyring>" >&2
    exit 2
fi
name=$1
package=$2
machine=$3
keyring=$4
case "$machine:$keyring" in
    x86_64:archlinux|aarch64:archlinuxarm) ;;
    *) echo "Unsupported architecture/keyring: $machine:$keyring" >&2; exit 2 ;;
esac
case "$name" in
    crossdesk|crossdesk-virtual-desktop-xfce) ;;
    *) echo "Unknown CrossDesk package: $name" >&2; exit 2 ;;
esac
[[ -r "$package" && -s "$package" ]]
[[ "$(uname -m)" == "$machine" ]]
# No Xfce preinstall: missing desktop dependencies must be detected here.
# Keep official repository signature checking. The local CI-built package is unsigned.
# The hosted ARM runner rejects pacman's Landlock ruleset in Docker.
# Disable only the download filesystem restriction for this disposable ARM test;
# retain syscall filtering, the download user, and repository signature checks.
pacman_cmd=(pacman)
if [[ "$machine" == aarch64 ]]; then
    pacman_cmd+=(--disable-sandbox-filesystem)
fi

pacman-key --init
pacman-key --populate "$keyring"
"${pacman_cmd[@]}" -Syu --noconfirm
"${pacman_cmd[@]}" -U --noconfirm "$package"
[[ "$(pacman -Q "$name")" == "$(pacman -Qp "$package")" ]]
pacman -Qkk "$name"

private=/usr/lib/crossdesk
grep -Fxq -- "$name" "$private/package-name"
grep -Fxq arch "$private/package-format"
test -x /usr/bin/crossdesk
for binary in crossdesk-bin crossdesk_updater; do
    test -x "$private/$binary"
    links="$(env -u LD_PRELOAD -u LD_AUDIT LD_LIBRARY_PATH="$private" ldd -r "$private/$binary" 2>&1)"
    printf '%s\n' "$links"
    if grep -Eq 'not found|undefined symbol:' <<< "$links"; then
        exit 1
    fi
done

useradd -m crossdesk-ci
# Check the installed launcher and dynamic loader without making remote connections.
runuser -u crossdesk-ci -- /usr/bin/crossdesk --headless-help | grep -F 'Linux headless options:'
if [[ "$name" == crossdesk-virtual-desktop-xfce ]]; then
    for executable in Xvfb startxfce4 xfce4-session xfwm4 xfce4-panel xfdesktop xfsettingsd thunar dbus-run-session; do
        command -v "$executable"
    done
    # Install only the inspection tool, after checking the package dependencies.
    "${pacman_cmd[@]}" -S --needed --noconfirm xorg-xprop
    # An isolated X session must become usable by an unprivileged user.
    # Do not launch the networked application or treat this as updater testing.
    runuser -u crossdesk-ci -- timeout 60s dbus-run-session -- bash -eu -c '
        export DISPLAY=:89 XDG_RUNTIME_DIR
        XDG_RUNTIME_DIR="$(mktemp -d)"
        xvfb= xfce=
        cleanup() {
            for pid in "$xfce" "$xvfb"; do
                if [[ -n "$pid" ]]; then kill "$pid" 2>/dev/null || true; fi
            done
            wait || true
            rm -rf "$XDG_RUNTIME_DIR"
        }
        trap cleanup EXIT
        Xvfb "$DISPLAY" -screen 0 800x600x24 -nolisten tcp &
        xvfb=$!
        for ((i=0; i<10; i++)); do
            if [[ -S /tmp/.X11-unix/X89 ]]; then break; fi
            kill -0 "$xvfb"
            sleep 1
        done
        test -S /tmp/.X11-unix/X89
        startxfce4 &
        xfce=$!
        for ((i=0; i<30; i++)); do
            # EWMH publishes the actual window manager window on the X root.
            wm="$(xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null |
                sed -n "s/.*# \(0x[[:xdigit:]]\+\).*/\1/p")"
            if [[ -n "$wm" ]] &&
                xprop -id "$wm" _NET_WM_NAME 2>/dev/null | grep -Fiq xfwm4; then
                echo "Xfce window manager started in Xvfb"
                exit 0
            fi
            kill -0 "$xfce"
            sleep 1
        done
        echo "Xfce did not start in Xvfb" >&2
        exit 1
    '
fi
