#!/usr/bin/env bash
set -euo pipefail

# Build Arch Linux packages (.pkg.tar.zst) from an existing release build.
# The layout matches package_deb.sh: /usr/bin/crossdesk, /usr/lib/crossdesk and
# desktop/icon entries. package-format beside package-name selects the pacman
# in-app update path.

export LC_ALL=C

if [[ $# -ne 2 ]]; then
    echo "Usage: $0 <amd64|arm64> <version>" >&2
    exit 2
fi

ARCH="$1"
INPUT_VERSION="$2"
case "$ARCH" in
    amd64) XMAKE_ARCH="x86_64"; PACMAN_ARCH="x86_64" ;;
    arm64) XMAKE_ARCH="arm64"; PACMAN_ARCH="aarch64" ;;
    *) echo "Unsupported architecture: $ARCH" >&2; exit 2 ;;
esac

PKGREL=1
MAINTAINER="CrossDesk"
DESCRIPTION="A simple cross-platform remote desktop client."
VIRTUAL_DESCRIPTION="CrossDesk with Xfce and Xvfb for independent virtual desktops."

# Runtime libraries linked or loaded by the desktop client on Arch Linux.
BASE_DEPENDS=(
    glibc gcc-libs libx11 libxext libxrender libxft fribidi libxrandr libxfixes
    libxcursor libxi libxcb libxv libxtst alsa-lib sndio libpulse libdrm dbus
    systemd-libs libglvnd at-spi2-core wayland libxkbcommon zlib
)
BASE_OPT_DEPENDS=(
    "fuse3: remote file browser mounting (or fuse2)"
    "polkit: authorization for in-app updates (pkexec)"
    "xdg-desktop-portal: Wayland screen capture"
    "pipewire: Wayland audio/video capture"
    "libayatana-appindicator: system tray icon"
    "vulkan-icd-loader: Vulkan video acceleration"
    "nvidia-utils: NVIDIA hardware video acceleration"
)
VIRTUAL_DEPENDS=(
    xorg-server-xvfb xfce4-session xfwm4 xfce4-settings xfce4-panel xfdesktop thunar
)

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/../../../.." && pwd)"

normalize_app_version() {
    local input="$1"
    local prefix=""
    local body="$input"

    if [[ "$body" == v* ]]; then
        prefix="v"
        body="${body#v}"
    fi

    if [[ "$body" =~ ^([0-9]+(\.[0-9]+){1,3})-([0-9]{8})-([0-9]+)$ ]]; then
        echo "${prefix}${BASH_REMATCH[1]}-${BASH_REMATCH[4]}-${BASH_REMATCH[3]}"
    else
        echo "$input"
    fi
}

APP_VERSION="$(normalize_app_version "$INPUT_VERSION")"
APP_VERSION_BODY="${APP_VERSION#v}"
if [[ ! "$APP_VERSION_BODY" =~ ^[0-9][0-9A-Za-z.+:~_-]*$ ]]; then
    echo "Invalid package version: $APP_VERSION_BODY" >&2
    exit 2
fi
# Arch pkgver cannot contain '-' and pkgrel is fixed at 1 for release packages.
# Mirror the client version ordering (base, patch, date) and pad a missing
# patch with 0, so 1.7.10.0.20261211 < 1.7.10.1.20261211 in pacman.
if [[ "$APP_VERSION_BODY" =~ ^([0-9]+(\.[0-9]+){1,3})-([0-9]{8})(-([0-9]+))?$ ]]; then
    if [[ -n "${BASH_REMATCH[5]:-}" ]]; then
        PKGVER="${BASH_REMATCH[1]}.${BASH_REMATCH[5]}.${BASH_REMATCH[3]}"
    else
        PKGVER="${BASH_REMATCH[1]}.0.${BASH_REMATCH[3]}"
    fi
elif [[ "$APP_VERSION_BODY" =~ ^([0-9]+(\.[0-9]+){1,3})-([0-9]+)-([0-9]{8})$ ]]; then
    PKGVER="${BASH_REMATCH[1]}.${BASH_REMATCH[3]}.${BASH_REMATCH[4]}"
else
    PKGVER="${APP_VERSION_BODY//-/.}"
fi

BUILD_BINARY="$PROJECT_ROOT/build/linux/$XMAKE_ARCH/release/crossdesk"
if [[ ! -x "$BUILD_BINARY" ]]; then
    echo "Missing release binary: $BUILD_BINARY" >&2
    echo "Build it first with: xmake f -m release -y && xmake b -vy crossdesk" >&2
    exit 1
fi

for command_name in readelf ldd strip bsdtar zstd gzip; do
    if ! command -v "$command_name" >/dev/null 2>&1; then
        echo "Required packaging command is missing: $command_name" >&2
        exit 1
    fi
done

WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/crossdesk-arch.XXXXXX")"
trap 'rm -rf "$WORK_DIR"' EXIT

TEMPLATE="$WORK_DIR/template"
PRIVATE_DIR="$TEMPLATE/usr/lib/crossdesk"
BIN_DIR="$TEMPLATE/usr/bin"
DESKTOP_DIR="$TEMPLATE/usr/share/applications"
ICON_BASE_DIR="$TEMPLATE/usr/share/icons/hicolor"

install -d "$BIN_DIR" "$PRIVATE_DIR" "$DESKTOP_DIR"
install -m 0755 "$BUILD_BINARY" "$PRIVATE_DIR/crossdesk-bin"
install -m 0755 "$(dirname "$BUILD_BINARY")/crossdesk_updater" "$PRIVATE_DIR/crossdesk_updater"

# PipeWire is deliberately optional. The Wayland capturer resolves PipeWire
# with dlopen() so the package does not force a runtime version.
if readelf -d "$BUILD_BINARY" \
    | grep -qE 'Shared library: \[libpipewire-0\.3\.so'; then
    echo "CrossDesk must not link directly to the optional PipeWire runtime" >&2
    exit 1
fi

# Resolve FUSE dynamically so either runtime can satisfy the dependency.
if readelf -d "$BUILD_BINARY" \
    | grep -E 'Shared library: \[libfuse' >/dev/null; then
    echo "CrossDesk must load FUSE 2 or 3 dynamically, not link to one ABI" >&2
    exit 1
fi

# Slint is intentionally built as a shared library and stays private to CrossDesk.
SLINT_NEEDED="$(readelf -d "$BUILD_BINARY" | sed -n \
    's/.*Shared library: \[\(libslint_cpp[^]]*\)\].*/\1/p' | head -n 1)"
if [[ -n "$SLINT_NEEDED" ]]; then
    SLINT_LIBRARY="$(dirname "$BUILD_BINARY")/$SLINT_NEEDED"
    if [[ ! -f "$SLINT_LIBRARY" ]]; then
        echo "Missing build-matched Slint runtime: $SLINT_LIBRARY" >&2
        echo "Build it first with: xmake b -vy crossdesk" >&2
        exit 1
    fi
    install -m 0755 "$SLINT_LIBRARY" "$PRIVATE_DIR/$SLINT_NEEDED"
    strip --strip-unneeded "$PRIVATE_DIR/$SLINT_NEEDED"
fi

# Check staged files with only their private runtime directory available.
for executable in crossdesk-bin crossdesk_updater; do
    dependency_report="$WORK_DIR/$executable.ldd"
    if ! env -u LD_PRELOAD -u LD_AUDIT LD_LIBRARY_PATH="$PRIVATE_DIR" \
        ldd -r "$PRIVATE_DIR/$executable" > "$dependency_report" 2>&1 || \
        grep -Eq 'not found|undefined symbol:' "$dependency_report"; then
        echo "Packaged runtime dependency check failed: $executable" >&2
        cat "$dependency_report" >&2
        exit 1
    fi
done
if [[ -n "$SLINT_NEEDED" ]] && \
   ! grep -Fq "$SLINT_NEEDED => $PRIVATE_DIR/$SLINT_NEEDED (" "$WORK_DIR/crossdesk-bin.ldd"; then
    echo "Packaged executable does not load its private Slint runtime" >&2
    cat "$WORK_DIR/crossdesk-bin.ldd" >&2
    exit 1
fi

cat > "$BIN_DIR/crossdesk" <<'EOF'
#!/bin/sh
private_lib_dir="/usr/lib/crossdesk"
if [ -n "${LD_LIBRARY_PATH:-}" ]; then
    export LD_LIBRARY_PATH="$private_lib_dir:$LD_LIBRARY_PATH"
else
    export LD_LIBRARY_PATH="$private_lib_dir"
fi
# The bundled fontconfig also needs the system directory to resolve the conf.d include.
if [ -z "${FONTCONFIG_FILE+x}" ] && [ -z "${FONTCONFIG_PATH+x}" ] && [ -r /etc/fonts/fonts.conf ]; then
    export FONTCONFIG_FILE=/etc/fonts/fonts.conf
    export FONTCONFIG_PATH=/etc/fonts
fi
exec /usr/lib/crossdesk/crossdesk-bin "$@"
EOF
chmod 0755 "$BIN_DIR/crossdesk"
ln -s crossdesk "$BIN_DIR/CrossDesk"

for size in 16 24 32 48 64 96 128 256; do
    install -d "$ICON_BASE_DIR/${size}x${size}/apps"
    install -m 0644 "$PROJECT_ROOT/apps/desktop/resources/linux/crossdesk_${size}x${size}.png" \
        "$ICON_BASE_DIR/${size}x${size}/apps/crossdesk.png"
done

cat > "$DESKTOP_DIR/crossdesk.desktop" <<EOF
[Desktop Entry]
Version=1.0
Name=CrossDesk
Comment=$DESCRIPTION
Exec=/usr/bin/crossdesk
Icon=crossdesk
StartupWMClass=crossdesk
Terminal=false
Type=Application
Categories=Utility;
EOF

cat > "$DESKTOP_DIR/crossdesk-remote-control.desktop" <<EOF
[Desktop Entry]
Version=1.0
Name=CrossDesk Remote Control
Comment=Active CrossDesk remote control sessions
Exec=/usr/bin/crossdesk
Icon=crossdesk
StartupWMClass=crossdesk-remote-control
Terminal=false
Type=Application
NoDisplay=true
EOF

BUILD_EPOCH="${SOURCE_DATE_EPOCH:-$(date +%s)}"

for package_name in crossdesk crossdesk-virtual-desktop-xfce; do
    ROOT="$WORK_DIR/pkg-$package_name"
    cp -a "$TEMPLATE" "$ROOT"
    install -d "$ROOT/usr/lib/crossdesk"
    printf '%s\n' "$package_name" > "$ROOT/usr/lib/crossdesk/package-name"
    printf 'arch\n' > "$ROOT/usr/lib/crossdesk/package-format"
    chmod 0644 "$ROOT/usr/lib/crossdesk/package-name" "$ROOT/usr/lib/crossdesk/package-format"

    description="$DESCRIPTION"
    depends=("${BASE_DEPENDS[@]}")
    conflicts=("crossdesk-virtual-desktop-xfce")
    replaces=("crossdesk-virtual-desktop-xfce")
    provides=()
    if [[ "$package_name" == "crossdesk-virtual-desktop-xfce" ]]; then
        description="$VIRTUAL_DESCRIPTION"
        depends+=("${VIRTUAL_DEPENDS[@]}")
        conflicts=("crossdesk")
        replaces=("crossdesk")
        provides=("crossdesk")
    fi

    installed_size="$(find "$ROOT/usr" -type f -printf '%s\n' | awk '{ total += $1 } END { print total + 0 }')"

    {
        echo "# Generated by package_arch.sh"
        echo "pkgname = $package_name"
        echo "pkgbase = $package_name"
        echo "xdata = pkgtype=pkg"
        echo "pkgver = ${PKGVER}-${PKGREL}"
        echo "pkgdesc = $description"
        echo "url = https://github.com/kunkundi/crossdesk"
        echo "builddate = $BUILD_EPOCH"
        echo "packager = $MAINTAINER"
        echo "size = $installed_size"
        echo "arch = $PACMAN_ARCH"
        echo "license = GPL-3.0-only"
        for dependency in "${depends[@]}"; do echo "depend = $dependency"; done
        for dependency in "${BASE_OPT_DEPENDS[@]}"; do echo "optdepend = $dependency"; done
        for conflict in "${conflicts[@]}"; do echo "conflict = $conflict"; done
        for replace in "${replaces[@]}"; do echo "replaces = $replace"; done
        for provide in "${provides[@]}"; do echo "provides = $provide"; done
    } > "$ROOT/.PKGINFO"
    touch -d "@$BUILD_EPOCH" "$ROOT/.PKGINFO"

    # pacman verifies installed files against the checksum entries in .MTREE.
    {
        printf '.PKGINFO\0'
        (cd "$ROOT" && find usr -mindepth 1 -print0) | LC_ALL=C sort -z
    } > "$WORK_DIR/mtree.list"
    (
        cd "$ROOT"
        LC_ALL=C bsdtar -cnf - --format=mtree \
            --uid 0 --gid 0 --uname root --gname root \
            --options='!all,use-set,type,uid,gid,mode,time,size,sha256,link' \
            --null --files-from "$WORK_DIR/mtree.list" --exclude .MTREE \
            | gzip -c -f -n > .MTREE
    )
    touch -d "@$BUILD_EPOCH" "$ROOT/.MTREE"

    {
        printf '.PKGINFO\0.MTREE\0'
        (cd "$ROOT" && find usr -mindepth 1 -print0) | LC_ALL=C sort -z
    } > "$WORK_DIR/package.list"

    OUTPUT_FILE="$PROJECT_ROOT/${package_name}-linux-${ARCH}-${APP_VERSION}.pkg.tar.zst"
    rm -f "$OUTPUT_FILE"
    (
        cd "$ROOT"
        # The staged files are ordinary copies; do not require a newer bsdtar
        # sparse-read switch than the Ubuntu 20.04 builder provides.
        LC_ALL=C bsdtar --no-fflags -cnf - \
            --uid 0 --gid 0 --uname root --gname root \
            --null --files-from "$WORK_DIR/package.list" \
            | zstd -T0 -q -c > "$OUTPUT_FILE"
    )

    bsdtar -tf "$OUTPUT_FILE" >/dev/null
    if ! bsdtar -tf "$OUTPUT_FILE" | grep -qx '.PKGINFO'; then
        echo "Arch package is missing .PKGINFO: $OUTPUT_FILE" >&2
        exit 1
    fi
    if [[ -n "$SLINT_NEEDED" ]] && \
       ! bsdtar -tf "$OUTPUT_FILE" | grep -qx "usr/lib/crossdesk/$SLINT_NEEDED"; then
        echo "Arch package is missing $SLINT_NEEDED" >&2
        exit 1
    fi

    echo "Arch package created: $OUTPUT_FILE"
done
