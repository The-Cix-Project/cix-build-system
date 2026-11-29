#!/bin/sh
set -eu

# `verbatim file` (ADR-0040, #323): a staged file that must reach the artifact
# byte for byte.  The composer's finalize strips every ELF, and one program, whose
# application is embedded in its own ELF and found by fixed offsets, installs, runs
# and reports the wrong version once stripped.  No check on the file can tell it
# apart, so the recipe says so, `explain` reports the paths so a finalizer can skip
# them, and the build fails if anything changed a declared file anyway.
#
# The finalizer here does what a mode file next to it says, so one script covers
# a finalizer that rewrites a declared file, removes it, rewrites an undeclared
# file, and does nothing.
cbs=${1:?usage: verbatim-test.sh CBS}
root=$(mktemp -d "${TMPDIR:-/tmp}/cbs-verbatim.XXXXXX")
trap 'rm -rf -- "${root:?}"' EXIT HUP INT TERM
case $cbs in
    /*) absolute_cbs=$cbs ;;
    *) absolute_cbs=$(CDPATH= cd -- "$(dirname -- "$cbs")" && pwd)/$(basename -- "$cbs") ;;
esac
fail() {
    echo "verbatim: $1" >&2
    exit 1
}

mkdir "$root/bin"
cat >"$root/bin/finalize" <<'SCRIPT'
#!/bin/sh
mode=$(cat "$(dirname "$0")/mode")
case $mode in
    touch-declared) printf 'stripped' >>"$1/usr/bin/tool" ;;
    remove-declared) rm -f "$1/usr/bin/tool" ;;
    touch-undeclared) printf 'stripped' >>"$1/usr/bin/other" ;;
    none) : ;;
esac
SCRIPT
chmod 755 "$root/bin/finalize"

# One recipe: `tool` is declared, `other` is not.  $1 is the declarations.
recipe() {
    printf '%s\n' 'package "p" {' '    version "1"' '    release 1' \
        '    format "cixpkg"' "    $1" '    build {' \
        '        mkdir "${dest}/usr/bin"' \
        '        write "${dest}/usr/bin/tool" "tool bytes\n" chmod 0755' \
        '        write "${dest}/usr/bin/other" "other bytes\n" chmod 0755' \
        '        symlink "${dest}/usr/bin/link" to "tool"' \
        '    }' '}'
}
recipe 'verbatim file "${dest}/usr/bin/tool"' >"$root/declared.cbs"
recipe '' >"$root/plain.cbs"

# run LABEL RECIPE MODE [OPTION...]: builds with the finalizer in MODE.
run() {
    label=$1 recipe_name=$2 mode=$3
    shift 3
    printf '%s' "$mode" >"$root/bin/mode"
    mkdir "$root/$label-ws"
    status=0
    "$absolute_cbs" build "$root/$recipe_name.cbs" --arch x86_64 \
        --staged "$root/$label-ws" --output "$root/$label.cixpkg" \
        --finalize-command finalize --command-path "$root/bin:/usr/bin:/bin" \
        "$@" >/dev/null 2>"$root/$label.err" || status=$?
    return "$status"
}
digest_of() { "$absolute_cbs" list "$root/$1.cixpkg" | awk -v p="$2" '$1 == "f" && $NF == p {print $4}'; }
tool_digest=$(printf 'tool bytes\n' | sha256sum | cut -d' ' -f1)

# A finalizer that rewrites a declared file fails the build and writes nothing.
status=0
run rewritten declared touch-declared || status=$?
[ "$status" -eq 3 ] || fail "a finalizer that rewrote a declared file exited $status, expected 3"
[ ! -e "$root/rewritten.cixpkg" ] || fail 'an artifact was written after a declared file was rewritten'
grep -q 'CPDL-E4007' "$root/rewritten.err" || fail 'the rewrite was not refused with CPDL-E4007'
grep -q 'verbatim file usr/bin/tool was changed by finalize after the recipe' "$root/rewritten.err" ||
    fail "the refusal does not name the file and the stage: $(head -1 "$root/rewritten.err")"
# ...or removes one.
status=0
run removed declared remove-declared || status=$?
[ "$status" -eq 3 ] || fail "a finalizer that removed a declared file exited $status"
[ ! -e "$root/removed.cixpkg" ] || fail 'an artifact was written after a declared file was removed'
grep -q 'verbatim file usr/bin/tool was removed by finalize' "$root/removed.err" ||
    fail 'the removal does not name the file and the stage'

# A finalizer that touches only an undeclared file is untouched by the rule, and
# one that leaves everything alone yields the bytes the recipe wrote.
run other declared touch-undeclared || fail 'rewriting an undeclared file was refused'
[ "$(digest_of other usr/bin/tool)" = "$tool_digest" ] || fail 'the declared file changed in a build that left it alone'
[ "$(digest_of other usr/bin/other)" != "$(printf 'other bytes\n' | sha256sum | cut -d' ' -f1)" ] ||
    fail 'the undeclared file was not rewritten, so the control proves nothing'
run kept declared none || fail 'a finalizer that changed nothing was refused'
[ "$(digest_of kept usr/bin/tool)" = "$tool_digest" ] || fail 'the declared file differs from what the recipe wrote'
# The control: without the declaration the same rewrite is accepted, so the
# failure above is the declaration's and not the finalizer's.
run control plain touch-declared || fail 'the same rewrite without a declaration was refused'
[ "$(digest_of control usr/bin/tool)" != "$tool_digest" ] || fail 'the control finalizer did not rewrite the file'

# A declaration must describe a staged regular file: a missing path, a
# directory and a symlink each describe nothing.
for case in 'missing|${dest}/usr/bin/nope' 'directory|${dest}/usr/bin' 'symlink|${dest}/usr/bin/link'; do
    kind=${case%%|*} path=${case#*|}
    recipe "verbatim file \"$path\"" >"$root/u-$kind.cbs"
    status=0
    run "u-$kind" "u-$kind" none || status=$?
    [ "$status" -eq 3 ] || fail "a verbatim declaration of a $kind exited $status, expected 3"
    [ ! -e "$root/u-$kind.cixpkg" ] || fail "an artifact was written for a $kind declaration"
    grep -q 'is not a staged regular file' "$root/u-$kind.err" ||
        fail "the $kind declaration was not refused for what it is: $(head -1 "$root/u-$kind.err")"
done

# CBS's own prune must leave a declared file alone.  strip-debug rewrites an ELF,
# so the control, undeclared, is stripped and the declared one keeps its bytes.
printf 'strip-debug\n' >"$root/policy"
elf() {
    printf '%s\n' 'package "p" {' '    version "1"' '    release 1' \
        '    format "cixpkg"' "    $1" '    build {' \
        '        mkdir "${dest}/usr/bin"' \
        '        write "${build}/helper.c" "int main(void) { return 0; }\n"' \
        '        run "tcc" { "${build}/helper.c" "-g" "-o" "${dest}/usr/bin/helper" }' \
        '    }' '}'
}
elf 'verbatim file "${dest}/usr/bin/helper"' >"$root/elf-declared.cbs"
elf '' >"$root/elf-plain.cbs"
# Every ELF is built in the same workspace path, because debug info embeds the
# path of the source it came from, so two workspaces would make byte-identical
# builds differ and the comparisons below would prove nothing.
build_elf() {
    label=$1 recipe_name=$2
    shift 2
    rm -rf "$root/elf-ws"
    mkdir "$root/elf-ws"
    "$absolute_cbs" build "$root/$recipe_name.cbs" --arch x86_64 --staged "$root/elf-ws" \
        --output "$root/$label.cixpkg" "$@" >/dev/null 2>"$root/$label.err" ||
        { cat "$root/$label.err" >&2; fail "$label did not build"; }
}
build_elf elf-unpruned elf-declared
build_elf elf-kept elf-declared --prune-policy "$root/policy"
build_elf elf-stripped elf-plain --prune-policy "$root/policy"
build_elf elf-plain-unpruned elf-plain
[ "$(digest_of elf-kept usr/bin/helper)" = "$(digest_of elf-unpruned usr/bin/helper)" ] ||
    fail 'strip-debug rewrote a declared file'
[ "$(digest_of elf-stripped usr/bin/helper)" != "$(digest_of elf-plain-unpruned usr/bin/helper)" ] ||
    fail 'strip-debug changed nothing in the control, so the prune check proves nothing'

# explain reports the declared paths, relative to the staged root, sorted.
recipe 'verbatim file "${dest}/usr/bin/tool" verbatim file "${dest}/usr/bin/other"' >"$root/two.cbs"
"$absolute_cbs" explain "$root/two.cbs" --json | grep -q '"verbatim":\["usr/bin/other","usr/bin/tool"\]' ||
    fail 'explain does not list two declarations sorted and relative'
"$absolute_cbs" explain "$root/plain.cbs" --json | grep -q '"verbatim":\[\]' ||
    fail 'explain does not report an empty list when nothing is declared'

# Each way a declaration can be malformed is a validation error.
for case in 'glob|verbatim file "${dest}/usr/bin/*"|CPDL-E3004' \
            'outside|verbatim file "/etc/passwd"|CPDL-E3004' \
            'parent|verbatim file "${dest}/../x"|CPDL-E3004' \
            'dir|verbatim file "${dest}/"|CPDL-E3004' \
            'empty|verbatim file ""|CPDL-E3004'; do
    kind=${case%%|*}
    rest=${case#*|}
    declaration=${rest%|*}
    code=${rest##*|}
    recipe "$declaration" >"$root/v-$kind.cbs"
    if "$absolute_cbs" validate "$root/v-$kind.cbs" >/dev/null 2>"$root/v-$kind.err"; then
        fail "the $kind declaration was accepted"
    fi
    grep -q "$code" "$root/v-$kind.err" || fail "the $kind declaration was not refused with $code"
done
recipe 'verbatim file "${dest}/usr/bin/tool" verbatim file "${dest}/usr/bin/tool"' >"$root/v-dup.cbs"
if "$absolute_cbs" validate "$root/v-dup.cbs" >/dev/null 2>"$root/v-dup.err"; then
    fail 'a duplicate declaration was accepted'
fi
grep -q 'CPDL-E3002' "$root/v-dup.err" || fail 'a duplicate declaration was not refused with CPDL-E3002'

# A declaration is not a build input of its own: the build and `cbs fingerprint`
# agree about a recipe that carries one.
mkdir "$root/fp-ws"
"$absolute_cbs" build "$root/declared.cbs" --arch x86_64 --staged "$root/fp-ws" --output "$root/fp.cixpkg" >/dev/null 2>&1 ||
    fail 'a recipe with a declaration did not build without a finalizer'
[ "$("$absolute_cbs" list "$root/fp.cixpkg" | sed -n 's/^metadata build_fingerprint //p')" = \
  "$("$absolute_cbs" fingerprint "$root/declared.cbs" --arch x86_64 | sed -n 's/^fingerprint //p')" ] ||
    fail 'cbs fingerprint disagrees with the build for a recipe with a verbatim declaration'

echo 'verbatim tests: PASS (a changed or removed declared file fails the build, an undeclared one does not, prune skips it, explain lists it, unmatched declarations are refused)'
