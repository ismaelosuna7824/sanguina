#!/bin/bash
# Checks that supporting Windows costs the macOS application nothing. Builds the bundle of this tree
# and of the commit where it left another branch, with the same compiler and flags, and fails if either
# binary has a function that the other tree does not have in its sources, or a text or a library that it
# did not have, if the bundle has a new file, or if a binary is larger by more than a page.
#
# Why a page: what LLVM inlines depends on hashes of the whole program. A capability in a
# `package.blood`, without a line of code, already moves 61 functions of `gestor` and 384 bytes, and
# files grow and shrink by pages of 16 KB.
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
# The functions, without the pieces that LLVM cuts out of them.
functions() { nm -j "$1" | grep -vE '\.cold\.[0-9]+$|_OUTLINED_FUNCTION_' | plain; }
# Which names of a list are not in the sources of before. What was inlined there may not be here.
unknown() {
    while read -r symbol; do
        name="$(sed -E 's/\$#?$//; s/.*[.$]//; s/_?#.*//' <<< "$symbol")"
        [[ -z "$name" ]] || git -C "$tmp/before/tree" grep -qwF "$name" -- '*.blood' '*.m' '*.c' || echo "$symbol"
    done
}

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
        # Texts of 8 letters or more in the binary that people get. Without a word it is code.
        shipped="$app/Contents/MacOS/$([[ $program == gestor ]] && echo sanguina || echo "$program")"
        strings -a -n 8 "$shipped" | grep -E '[A-Za-z]{5}' | plain | uniq > "$tmp/$side/$program.texts"
        otool -L "$tmp/$side/$program" | tail -n +2 | awk '{ print $1 }' | sort > "$tmp/$side/$program.libraries"
    done
done

bad=0
complain() { echo "error: $*" >&2; bad=1; }
size() { awk -v name="$2" '$2 == name { print $1 }' "$tmp/$1/files"; }
total() { awk '{ sum += $1 } END { print sum }' "$tmp/$1/files"; }

# And its hashes in the signature.
page=$((16384 + 256))
echo "compared with $base"
for file in ./Contents/MacOS/sanguina ./Contents/MacOS/fondo; do
    was="$(size before "$file")" is="$(size after_ "$file")"
    echo "$file: $was bytes before, $is now"
    (( is <= was + page )) || complain "$file grew by $((is - was)) bytes"
done
was="$(total before)" is="$(total after_)"
echo "bundle: $was bytes before, $is now"
(( is <= was + 2 * page )) || complain "the bundle grew by $((is - was)) bytes"
new="$(comm -13 <(cut -d ' ' -f 2- "$tmp/before/files" | sort) <(cut -d ' ' -f 2- "$tmp/after_/files" | sort))"
[[ -z "$new" ]] || complain "new files in the bundle: $new"

for program in gestor fondo; do
    was="$(wc -l < "$tmp/before/$program.functions" | tr -d ' ')" is="$(wc -l < "$tmp/after_/$program.functions" | tr -d ' ')"
    echo "$program: $was functions before, $is now"
    # What was inlined before may have a name now, but only a little of it.
    (( is <= was + was / 1000 )) || complain "$program has $((is - was)) more functions"
    new="$(comm -13 <(uniq "$tmp/before/$program.functions") <(uniq "$tmp/after_/$program.functions") | grep -vE '^(_blood\$std\.|___blood_)' | unknown)"
    [[ -z "$new" ]] || complain "$program has new functions: $(head -40 <<< "$new")"
    for what in texts libraries; do
        new="$(comm -13 "$tmp/before/$program.$what" "$tmp/after_/$program.$what")"
        [[ -z "$new" ]] || complain "$program has new $what: $(head -40 <<< "$new")"
    done
done
exit "$bad"
