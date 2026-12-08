#!/usr/bin/env bash
set -euo pipefail

# Build for the native architecture of coreaudiod, including when CrossDesk
# itself runs under Rosetta. The same component ships in the app and installer.
script_dir="$(cd "$(dirname "$0")" && pwd)"
desktop_dir="$(cd "$script_dir/../.." && pwd)"
destination="${1:?Expected output package path}"
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
driver="$stage/root/CrossDeskMicrophone.driver"
mkdir -p "$driver/Contents/MacOS" "$(dirname "$destination")"
install -m 0644 "$desktop_dir/resources/macos/CrossDeskMicrophone-Info.plist" "$driver/Contents/Info.plist"
xcrun --sdk macosx clang++ -std=c++17 -O2 -bundle -fvisibility=hidden \
    -arch arm64 -arch x86_64 -mmacosx-version-min=14.0 \
    "$desktop_dir/src/platform/macos/virtual_microphone/crossdesk_microphone.cpp" \
    -framework CoreFoundation -framework CoreAudio -o "$driver/Contents/MacOS/CrossDeskMicrophone"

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
echo "Signing the virtual microphone driver"
codesign "${sign_args[@]}" "$driver"
codesign --verify --strict "$driver"

# An AudioServerPlugIn must always be delivered to HAL's fixed search path.
echo '<plist version="1.0"><array/></plist>' > "$stage/components.plist"
echo "Building the virtual microphone installer: $destination"
pkgbuild --root "$stage/root" --component-plist "$stage/components.plist" \
    --identifier cn.crossdesk.microphone.driver --version 1 \
    --install-location /Library/Audio/Plug-Ins/HAL --ownership recommended \
    ${pkg_args[@]+"${pkg_args[@]}"} "$destination"
