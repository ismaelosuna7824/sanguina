#!/bin/bash
# Checks that supporting Windows costs the macOS application nothing. Builds the bundle of this tree
# and of the commit where it left another branch, with the same compiler and flags, and fails if a
# binary or the bundle is larger, if a file is new, or if either binary has a function, a text or a
# library that it did not have.
#
# Usage: scripts/macos_unchanged.sh [branch or commit to compare with]
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
base="$(git -C "$root" merge-base HEAD "${1:-origin/main}")"
tmp="$(cd "$(mktemp -d)" && pwd -P)"
trap 'git -C "$root" worktree remove --force "$tmp/before/tree" 2>/dev/null || true; rm -rf "$tmp"' EXIT
[[ ! -d "$root/toolchain" ]] || export PATH="$root/toolchain:$PATH"

# Both are built at a path of the same length, in case a binary mentions it.
mkdir "$tmp/before" "$tmp/after_"
git -C "$root" worktree add --quiet --detach "$tmp/before/tree" "$base"
mkdir "$tmp/after_/tree"
(cd "$root" && git ls-files -z --cached --others --exclude-standard | tar -cf - --null -T -) | tar -xf - -C "$tmp/after_/tree"

# Names have hashes of the code around them, and texts can have line numbers: only what is left counts.
plain() { sed -E -e 's/[0-9a-f]{12,}/#/g' -e 's/:[0-9]+$/:#/' | sort; }
# How many functions have each name. Without the hash, many share one.
functions() { nm -j "$1" | plain | uniq -c | awk '{ n = $1; $1 = ""; for (i = 1; i <= n; i++) print i $0 }' | sort; }

for side in before after_; do
    (
        cd "$tmp/$side/tree"
        gestor/empaquetar.sh "$PWD" "$tmp/$side/out" >/dev/null
        for program in gestor fondo; do blood build "$program.main" --release --symbols -o "$tmp/$side/$program" >/dev/null; done
    )
    app="$(echo "$tmp/$side/out/"*.app)"
    (cd "$app" && find . -type f -print0 | xargs -0 stat -f '%z %N' | sort -k 2) > "$tmp/$side/files"
    for program in gestor fondo; do
        functions "$tmp/$side/$program" > "$tmp/$side/$program.functions"
        # Texts of 8 letters or more in the binary that people get.
        shipped="$app/Contents/MacOS/$([[ $program == gestor ]] && echo sanguina || echo "$program")"
        strings -a -n 8 "$shipped" | plain | uniq > "$tmp/$side/$program.texts"
        otool -L "$tmp/$side/$program" | tail -n +2 | awk '{ print $1 }' | sort > "$tmp/$side/$program.libraries"
    done
done

bad=0
complain() { echo "error: $*" >&2; bad=1; }
size() { awk -v name="$2" '$2 == name { print $1 }' "$tmp/$1/files"; }
total() { awk '{ sum += $1 } END { print sum }' "$tmp/$1/files"; }

echo "compared with $base"
for file in ./Contents/MacOS/sanguina ./Contents/MacOS/fondo; do
    was="$(size before "$file")" is="$(size after_ "$file")"
    echo "$file: $was bytes before, $is now"
    (( is <= was )) || complain "$file grew by $((is - was)) bytes"
done
was="$(total before)" is="$(total after_)"
echo "bundle: $was bytes before, $is now"
(( is <= was )) || complain "the bundle grew by $((is - was)) bytes"
new="$(comm -13 <(cut -d ' ' -f 2- "$tmp/before/files" | sort) <(cut -d ' ' -f 2- "$tmp/after_/files" | sort))"
[[ -z "$new" ]] || complain "new files in the bundle: $new"

for program in gestor fondo; do
    echo "$program: $(wc -l < "$tmp/before/$program.functions" | tr -d ' ') functions before, $(wc -l < "$tmp/after_/$program.functions" | tr -d ' ') now"
    for what in functions texts libraries; do
        new="$(comm -13 "$tmp/before/$program.$what" "$tmp/after_/$program.$what")"
        [[ -z "$new" ]] || complain "$program has new $what: $(head -40 <<< "$new")"
    done
done
exit "$bad"
