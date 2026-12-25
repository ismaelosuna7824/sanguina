#!/bin/bash
# Builds "out/<name>.app" for Apple silicon: the application and `fondo`, signed ad hoc, with
# their license and notices. Uses only tools of macOS and the workspace's own compiler.
#
# Usage: gestor/empaquetar.sh [workspace folder] [output folder] [fondo binary]
# Without a binary, `fondo` is built from the workspace.
set -euo pipefail

die() { echo "error: $*" >&2; exit 1; }

here="$(cd "$(dirname "$0")" && pwd)"
work="$(cd "${1:-$here/..}" && pwd)"
root="$(cd "$here/.." && pwd)"
out="${2:-$root/out}"
player="${3:+$(cd "$(dirname "$3")" && pwd)/$(basename "$3")}"
export PATH="$root/toolchain:$PATH"
[[ "$(uname -sm)" == "Darwin arm64" ]] || die "only for Apple silicon Macs"
for tool in blood sips iconutil plutil codesign lipo otool vtool; do command -v "$tool" >/dev/null || die "\`$tool\` not found"; done

constant() { sed -n "s/^pub const $1: str = \"\(.*\)\"\$/\1/p" "$here/name.blood"; }
name="$(constant APP_NAME)"
id="$(constant APP_ID)"
[[ -n "$name" && -n "$id" ]] || die "no name in name.blood"
executable="$(tr "[:upper:]" "[:lower:]" <<< "$name")"
named() { sed -e "s/@NAME@/$name/g" -e "s/@ID@/$id/g" -e "s/@EXECUTABLE@/$executable/g" "$1"; }
version="$(constant VERSION)"
[[ -n "$version" ]] || die "no version in name.blood"

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
app="$tmp/$name.app"
contents="$app/Contents"
mkdir -p "$contents/MacOS" "$contents/Resources" "$out"

echo "==> building"
# The application waits most of the time, so it is built small. `fondo` draws, so it is built fast.
(cd "$work" && blood build gestor.main --release --opt z --lto full -o "$contents/MacOS/$executable" && if [[ -n "$player" ]]; then cp "$player" "$contents/MacOS/fondo"; else blood build fondo.main --release -o "$contents/MacOS/fondo"; fi)

echo "==> assembling"
cp -R "$here/assets" "$contents/Resources/assets"
for l in "$here"/*.lproj; do
    mkdir "$contents/Resources/$(basename "$l")"
    named "$l/InfoPlist.strings" > "$contents/Resources/$(basename "$l")/InfoPlist.strings"
done
cp "$root/LICENSE" "$contents/Resources/"
cat "$root/NOTICE" "$here/NOTICE" "$root/bloqueo/NOTICE" > "$contents/Resources/NOTICE"
iconset="$tmp/AppIcon.iconset"
mkdir "$iconset"
for size in 16 32 128 256 512; do
    sips -s format png -z "$size" "$size" "$here/assets/logo.svg" --out "$iconset/icon_${size}x${size}.png" >/dev/null
    sips -s format png -z $((size * 2)) $((size * 2)) "$here/assets/logo.svg" --out "$iconset/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns "$iconset" -o "$contents/Resources/AppIcon.icns"

plist="$contents/Info.plist"
named "$here/Info.plist" > "$plist"
plutil -insert CFBundleShortVersionString -string "$version" "$plist"
plutil -insert CFBundleVersion -string "$version" "$plist"
plutil -lint "$plist" >/dev/null

echo "==> checking"
for binary in "$contents/MacOS/"*; do
    [[ "$(lipo -archs "$binary")" == arm64 ]] || die "$binary is not arm64"
    foreign="$(otool -L "$binary" | tail -n +2 | awk '{ print $1 }' | grep -Ev '^(/usr/lib/|/System/)' || true)"
    [[ -z "$foreign" ]] || die "$binary needs libraries that are not part of macOS: $foreign"
    codesign --force --sign - --timestamp=none "$binary"
done
codesign --force --sign - --timestamp=none "$app"
codesign --verify --deep --strict "$app"

rm -rf "$out/$name.app"
mv "$app" "$out/"
echo "$out/$name.app"
