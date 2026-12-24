#!/bin/bash
# Makes the files of a release: the archive that the updater downloads, the disk image for people, the
# signed description of the update, and their SHA-256 sums.
#
# Usage: scripts/package.sh <version> [output folder] [fondo binary]
#
# <version> has to be the VERSION in gestor/name.blood. The release key comes in the environment as
# SANGUINA_RELEASE_KEY, in PEM. Without it everything is built and the update files stay unsigned, so
# that no installed copy accepts them.
set -euo pipefail
set +x

# Nothing that is started from here on inherits the key.
key="${SANGUINA_RELEASE_KEY:-}"
unset SANGUINA_RELEASE_KEY
umask 022

die() { echo "error: $*" >&2; exit 1; }

root="$(cd "$(dirname "$0")/.." && pwd)"
[[ $# -ge 1 && $# -le 3 ]] || die "usage: scripts/package.sh <version> [output folder] [fondo binary]"
version="$1"
out="${2:-$root/out/release}"
constant() { sed -n "s/^pub const $1: str = \"\(.*\)\"\$/\1/p" "$root/gestor/name.blood"; }
name="$(constant APP_NAME)"
public="$(constant UPDATE_KEY)"
[[ "$version" == "$(constant VERSION)" ]] || die "the version in gestor/name.blood is $(constant VERSION), not $version"

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
"$root/gestor/empaquetar.sh" "$root" "$tmp/image" ${3:+"$3"}
app="$tmp/image/$name.app"
minimum="$(plutil -extract LSMinimumSystemVersion raw -o - "$app/Contents/Info.plist")"

mkdir -p "$out"
out="$(cd "$out" && pwd)"
base="$name-$version-macos-arm64"
files=("$base.zip" "$base.dmg" update.json)
rm -f "$out/$base.zip" "$out/$base.dmg" "$out/update.json" "$out/update.json.sig" "$out/SHA256SUMS.txt"

echo "==> archive"
ditto -c -k --norsrc --noextattr --noqtn --keepParent "$app" "$out/$base.zip"

echo "==> disk image"
ln -s /Applications "$tmp/image/Applications"
hdiutil create -quiet -fs HFS+ -format UDZO -volname "$name $version" -srcfolder "$tmp/image" "$out/$base.dmg"

echo "==> update files"
size="$(stat -f %z "$out/$base.zip")"
sha="$(shasum -a 256 "$out/$base.zip" | cut -d ' ' -f 1)"
printf '{\n  "version": "%s",\n  "minimum_macos": "%s",\n  "file": "%s",\n  "size": %s,\n  "sha256": "%s"\n}\n' \
    "$version" "$minimum" "$base.zip" "$size" "$sha" > "$out/update.json"
if [[ -n "$key" ]]; then
    # `printf` is part of the shell, so the key is never on a command line or on the disk.
    /usr/bin/openssl dgst -sha256 -sign <(printf '%s\n' "$key") -out "$tmp/sig" "$out/update.json" 2>/dev/null || die "cannot sign: SANGUINA_RELEASE_KEY is not a private key in PEM"
    unset key
    # The application has the public key: a release signed with another one would reach nobody.
    # The bytes before the point say "a point of P-256" in DER.
    printf '3059301306072a8648ce3d020106082a8648ce3d030107034200%s' "$public" | xxd -r -p > "$tmp/public.der"
    /usr/bin/openssl pkey -pubin -inform DER -in "$tmp/public.der" -out "$tmp/public.pem" 2>/dev/null || die "UPDATE_KEY in gestor/name.blood is not a point of P-256"
    /usr/bin/openssl dgst -sha256 -verify "$tmp/public.pem" -signature "$tmp/sig" "$out/update.json" >/dev/null 2>&1 || die "SANGUINA_RELEASE_KEY is not the key of UPDATE_KEY in gestor/name.blood"
    cp "$tmp/sig" "$out/update.json.sig"
    files+=(update.json.sig)
else
    echo "warning: no SANGUINA_RELEASE_KEY: update.json is unsigned and no installed copy will accept it" >&2
fi
(cd "$out" && shasum -a 256 "${files[@]}" > SHA256SUMS.txt && cat SHA256SUMS.txt)
