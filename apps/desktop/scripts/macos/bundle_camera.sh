#!/usr/bin/env bash
set -euo pipefail

# Build the CoreMediaIO DAL virtual camera plugin for the native architecture
# of the camera stack, including when CrossDesk itself runs under Rosetta.
script_dir="$(cd "$(dirname "$0")" && pwd)"
desktop_dir="$(cd "$script_dir/../.." && pwd)"
destination="${1:?Expected output package path}"
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
plugin="$stage/root/CrossDeskCamera.plugin"
mkdir -p "$plugin/Contents/MacOS" "$(dirname "$destination")"
install -m 0644 "$desktop_dir/resources/macos/CrossDeskCamera-Info.plist" "$plugin/Contents/Info.plist"
xcrun --sdk macosx clang++ -std=c++17 -O2 -bundle -fvisibility=hidden \
    -arch arm64 -arch x86_64 -mmacosx-version-min=13.0 \
    -I"$desktop_dir/src" \
    "$desktop_dir/src/platform/macos/virtual_camera/dal/crossdesk_camera_plugin.cpp" \
    -framework CoreFoundation -framework CoreMediaIO -framework CoreMedia \
    -framework CoreVideo -framework IOKit \
    -o "$plugin/Contents/MacOS/CrossDeskCamera"

identity="${CROSSDESK_MACOS_SIGN_IDENTITY:--}"
sign_args=(--force --sign "$identity")
pkg_args=()
if [[ "$identity" != "-" ]]; then
    sign_args+=(--options runtime --timestamp)
fi
if [[ -n "${CROSSDESK_MACOS_INSTALLER_IDENTITY:-}" ]]; then
    pkg_args+=(--sign "$CROSSDESK_MACOS_INSTALLER_IDENTITY" --timestamp)
fi
if [[ -n "${CROSSDESK_MACOS_KEYCHAIN:-}" ]]; then
    sign_args+=(--keychain "$CROSSDESK_MACOS_KEYCHAIN")
    pkg_args+=(--keychain "$CROSSDESK_MACOS_KEYCHAIN")
fi
echo "Signing the virtual camera plugin"
codesign "${sign_args[@]}" "$plugin"
codesign --verify --strict "$plugin"

# CoreMediaIO DAL plugins are loaded from the fixed DAL search path.
echo '<plist version="1.0"><array/></plist>' > "$stage/components.plist"
echo "Building the virtual camera installer: $destination"
pkgbuild --root "$stage/root" --component-plist "$stage/components.plist" \
    --identifier cn.crossdesk.camera.driver --version 1 \
    --install-location /Library/CoreMediaIO/Plug-Ins/DAL --ownership recommended \
    ${pkg_args[@]+"${pkg_args[@]}"} "$destination"
