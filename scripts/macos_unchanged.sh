#!/bin/bash
# Checks that supporting Windows costs the macOS application nothing: builds the bundle of this tree and of
# the commit where it left another branch, and fails unless both have the same files, byte for byte.
#
# What keeps it so, measured one change at a time:
# - Shared files keep the line numbers of the other branch: the texts of a trap name them. So a branch for
#   Windows stands on the line of the statement before or after it.
# - No new declaration in a package that macOS has, not even an unused constant, and no new service in the
#   `needs` of a function: names of types and the order of the code depend on them. Declarations for Windows
#   go to packages of their own, whose names sort after all the others (`ventanas*`).
# - Some small functions change with any branch, because the compiler decides by their size whether to inline
#   them. There the branch goes to their callers.
#
# Usage: scripts/macos_unchanged.sh [branch or commit to compare with]
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
base="$(git -C "$root" merge-base HEAD "${1:-origin/main}")"
tmp="$(cd "$(mktemp -d)" && pwd -P)"
trap 'rm -rf "$tmp"' EXIT
[[ ! -d "$root/toolchain" ]] || export PATH="$root/toolchain:$PATH"

# Without an earlier store, and at the same path, so that nothing but the sources can differ.
build() {
    mkdir "$tmp/tree"
    tar -xf - -C "$tmp/tree"
    "$tmp/tree/gestor/empaquetar.sh" "$tmp/tree" "$tmp/$1" >/dev/null
    # Again with the names of the functions, and with the options of `empaquetar.sh`.
    (cd "$tmp/tree" && blood build gestor.main --release --opt z --lto full --symbols -o "$tmp/$1/gestor" >/dev/null && blood build fondo.main --release --symbols -o "$tmp/$1/fondo" >/dev/null)
    rm -rf "$tmp/tree"
}
echo "comparing with $base"
git -C "$root" archive "$base" | build before
(cd "$root" && git ls-files -z --cached --others --exclude-standard | while IFS= read -r -d '' f; do [[ ! -f "$f" ]] || printf '%s\0' "$f"; done | tar -cf - --null -T -) | build after

app() { echo "$tmp/$1/"*.app; }
if diff -r "$(app before)" "$(app after)"; then
    (cd "$(app after)" && shasum -a 256 Contents/MacOS/*)
    echo "the macOS application is the same, byte for byte"
    exit 0
fi
# The signature of the application covers `fondo` too, so the file of the manager differs when only `fondo` does.
# Where to look: the functions that are new, gone or of another size.
sizes() { nm -n "$1" | awk '$2 ~ /^[tT]$/ { if (name != "") print name, strtonum16($1) - at; name = $3; at = strtonum16($1) } function strtonum16(h, i, n) { for (i = 1; i <= length(h); i++) n = n * 16 + index("0123456789abcdef", substr(h, i, 1)) - 1; return n }' | grep -v _OUTLINED_FUNCTION_ | sort; }
for program in gestor fondo; do
    echo "== $program" >&2
    if cmp -s "$tmp/before/$program" "$tmp/after/$program"; then echo "the same" >&2; continue; fi
    diff <(sizes "$tmp/before/$program") <(sizes "$tmp/after/$program") | head -40 >&2 || true
done
echo "error: the macOS application changed" >&2
exit 1
