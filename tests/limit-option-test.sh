#!/bin/sh
set -eu

# Every recipe command ran under an 8 GiB address-space ceiling that nothing
# could change, which a node build cannot live under: V8 and WebAssembly reserve
# about 10 GiB of address space per WebAssembly memory however little they use,
# so yarn died at under 1 GiB of real memory (#324).  The composer, which bounds
# a build's memory by cgroup, may now set the ceiling or remove it with
# --limit-address-space-mb, and the default is unchanged.
#
# What a child can see of its own limit is asserted, from /proc/self/limits as the
# child reads it, and not what the option parser stored.  `0` sets no limit at
# all, so a child inherits whatever the composer has: raising a hard limit needs a
# capability a build does not have, which is why `0` is "none set" and not
# "infinity".  Like ${jobs}, a ceiling is policy and not a build input, so the
# fingerprint must not move.
cbs=${1:?usage: limit-option-test.sh CBS}
root=$(mktemp -d "${TMPDIR:-/tmp}/cbs-limit-option.XXXXXX")
trap 'rm -rf -- "${root:?}"' EXIT HUP INT TERM
case $cbs in
    /*) absolute_cbs=$cbs ;;
    *) absolute_cbs=$(CDPATH= cd -- "$(dirname -- "$cbs")" && pwd)/$(basename -- "$cbs") ;;
esac

printf '%s\n' 'package "p" {' '    version "1"' '    release 1' \
    '    format "cixpkg"' \
    '    build { run "cat" { "/proc/self/limits" stdout file "${dest}/limits" } }' \
    '}' >"$root/recipe.cbs"

fail() {
    echo "limit option: $1" >&2
    exit 1
}

# built LABEL [OPTION...] -> builds into $root/LABEL-ws
built() {
    label=$1
    shift
    mkdir "$root/$label-ws"
    "$absolute_cbs" build "$root/recipe.cbs" --arch x86_64 \
        --staged "$root/$label-ws" --output "$root/$label.cixpkg" "$@" \
        >/dev/null 2>"$root/$label.err"
}
seen() { grep 'Max address space' "$root/$1-ws/dest/limits" | tr -s ' ' | sed 's/ *$//'; }
own=$(grep 'Max address space' /proc/self/limits | tr -s ' ' | sed 's/ *$//')
mib() { echo "Max address space $(($1 * 1048576)) $(($1 * 1048576)) bytes"; }

# The default is unchanged.
built default || fail 'a build without the option failed'
[ "$(seen default)" = "$(mib 8192)" ] ||
    fail "the default ceiling is not 8192 MiB: $(seen default)"

# An explicit value is used as given, higher or lower, in both spellings.
built raised --limit-address-space-mb 16384 || fail '--limit-address-space-mb 16384 was refused'
[ "$(seen raised)" = "$(mib 16384)" ] ||
    fail "16384 gave: $(seen raised)"
built lowered --limit-address-space-mb=4096 || fail '--limit-address-space-mb=4096 was refused'
[ "$(seen lowered)" = "$(mib 4096)" ] ||
    fail "4096 gave: $(seen lowered)"
# In last position, where an option the parser does not assign would fall into
# its --events catch-all.
built last --events jsonl --limit-address-space-mb 2048 ||
    fail '--limit-address-space-mb after --events was refused'
[ "$(seen last)" = "$(mib 2048)" ] ||
    fail "2048 after --events gave: $(seen last)"

# Zero sets no limit, so the child has what the composer has.
built none --limit-address-space-mb 0 || fail '--limit-address-space-mb 0 was refused'
[ "$(seen none)" = "$own" ] ||
    fail "0 gave '$(seen none)', expected what the composer has: '$own'"
# Including when the composer is itself capped: nothing is raised, because a
# build has no capability to, and lowering still works under it.
mkdir "$root/capped-ws" "$root/capped-low-ws"
sh -c "ulimit -v 8388608; exec \"$absolute_cbs\" build \"$root/recipe.cbs\" --arch x86_64 --staged \"$root/capped-ws\" --output \"$root/capped.cixpkg\" --limit-address-space-mb 0" \
    >/dev/null 2>&1 || fail '0 under a capped composer failed'
[ "$(seen capped)" = "$(mib 8192)" ] ||
    fail "0 under an 8 GiB composer should inherit 8 GiB, got: $(seen capped)"
sh -c "ulimit -v 8388608; exec \"$absolute_cbs\" build \"$root/recipe.cbs\" --arch x86_64 --staged \"$root/capped-low-ws\" --output \"$root/capped-low.cixpkg\" --limit-address-space-mb 2048" \
    >/dev/null 2>&1 || fail 'a lower value under a capped composer failed'
[ "$(seen capped-low)" = "$(mib 2048)" ] ||
    fail "2048 under an 8 GiB composer gave: $(seen capped-low)"

# Anything that is not a plain non-negative integer is a usage error, exit 2.
for bad in -1 abc 1.5 3x +3 99999999999999999999 ' 3'; do
    mkdir "$root/bad-$bad-ws"
    status=0
    "$absolute_cbs" build "$root/recipe.cbs" --arch x86_64 \
        --staged "$root/bad-$bad-ws" --output "$root/bad-$bad.cixpkg" \
        --limit-address-space-mb "$bad" >/dev/null 2>"$root/bad-$bad.err" || status=$?
    [ "$status" -eq 2 ] || fail "--limit-address-space-mb '$bad' exited $status, expected 2"
    grep -q 'CBS-E1026' "$root/bad-$bad.err" ||
        fail "--limit-address-space-mb '$bad' was not refused with CBS-E1026"
    [ ! -e "$root/bad-$bad.cixpkg" ] || fail "'$bad' wrote an artifact"
done

# A ceiling is not a build input.
fingerprint_of() { "$absolute_cbs" list "$root/$1.cixpkg" | sed -n 's/^metadata build_fingerprint //p'; }
[ -n "$(fingerprint_of default)" ] || fail 'the artifact records no build fingerprint'
for label in raised lowered none; do
    [ "$(fingerprint_of default)" = "$(fingerprint_of $label)" ] ||
        fail "the build fingerprint changed with the ceiling ($label)"
done
[ "$(fingerprint_of default)" = "$("$absolute_cbs" fingerprint "$root/recipe.cbs" --arch x86_64 | sed -n 's/^fingerprint //p')" ] ||
    fail 'cbs fingerprint disagrees with the build'

echo 'limit option tests: PASS (default 8 GiB, raised and lowered as given, 0 inherits, bad values refused, the fingerprint ignores it)'
