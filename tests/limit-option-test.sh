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
    '    build { run "cat" { "/proc/self/limits" timeout 60s stdout file "${dest}/limits" } }' \
    '}' >"$root/recipe.cbs"

# On failure say what the last build printed: this test also runs inside a
# recipe's own check phase, where nobody can rerun it with a debugger.
last_err=
fail() {
    echo "limit option: $1" >&2
    [ -z "$last_err" ] || [ ! -s "$last_err" ] || sed 's/^/limit option:   | /' "$last_err" >&2
    exit 1
}

# built LABEL [OPTION...] -> builds into $root/LABEL-ws
built() {
    label=$1
    shift
    mkdir "$root/$label-ws"
    last_err=$root/$label.err
    "$absolute_cbs" build "$root/recipe.cbs" --arch x86_64 \
        --staged "$root/$label-ws" --output "$root/$label.cixpkg" "$@" \
        >/dev/null 2>"$last_err"
}
seen() { grep 'Max address space' "$root/$1-ws/dest/limits" | tr -s ' ' | sed 's/ *$//'; }
own=$(grep 'Max address space' /proc/self/limits | tr -s ' ' | sed 's/ *$//')
mib() { echo "Max address space $(($1 * 1048576)) $(($1 * 1048576)) bytes"; }

# Compare both columns with the inherited hard limit in kernel units.
# Shells count file blocks differently, so read the byte count from procfs.
(
    ulimit -Sf 1048576 && ulimit -Hf 1048576 || fail 'cannot cap file size'
    bytes=$(awk '/^Max file size / {print $5}' /proc/self/limits)
    built files || fail 'build under a file size cap failed'
    grep -Eq "^Max file size +$bytes +$bytes +bytes" "$root/files-ws/dest/limits" ||
        fail "expected both file size limits to be $bytes bytes"
)
(
    ulimit -Sn 512 && ulimit -Hn 512 || fail 'cannot cap open files'
    # The timeout would give 61 CPU seconds without this lower ceiling.
    ulimit -t 30 || fail 'cannot cap CPU time'
    built descriptors || fail 'build under open file and CPU caps failed'
    limits=$root/descriptors-ws/dest/limits
    grep -Eq '^Max open files +512 +512 +' "$limits" ||
        fail 'expected both open file limits to be 512'
    grep -Eq '^Max cpu time +30 +30 +seconds' "$limits" ||
        fail 'expected both CPU limits to be 30 seconds'
    processes=$(awk '/^Max processes / {print $4}' /proc/self/limits)
    if [ "$processes" = unlimited ] || [ "$processes" -gt 4096 ]; then
        processes=4096
    fi
    grep -Eq "^Max processes +$processes +$processes +" "$limits" ||
        fail "expected both process limits to be $processes"
)

hard=$(awk '/^Max address space / {print $5}' /proc/self/limits)
default_bytes=8589934592
cap=4096
if [ "$hard" != unlimited ] && [ "$hard" -lt "$default_bytes" ]; then
    default_bytes=$hard
    if [ "$hard" -lt $((cap * 1048576)) ]; then
        cap=$((hard / 1048576))
    fi
fi
lower=$((cap / 2))
built default || fail 'a build without the option failed'
[ "$(seen default)" = "Max address space $default_bytes $default_bytes bytes" ] ||
    fail "wrong default ceiling: $(seen default)"

# An explicit value is used as given, higher or lower, in both spellings.
if [ "$hard" = unlimited ]; then
    built raised --limit-address-space-mb 16384 || fail '--limit-address-space-mb 16384 was refused'
    [ "$(seen raised)" = "$(mib 16384)" ] ||
        fail "16384 gave: $(seen raised)"
fi
built lowered --limit-address-space-mb="$cap" || fail 'explicit ceiling was refused'
[ "$(seen lowered)" = "$(mib "$cap")" ] ||
    fail "$cap gave: $(seen lowered)"
# In last position, where an option the parser does not assign would fall into
# its --events catch-all.
built last --events jsonl --limit-address-space-mb "$lower" ||
    fail '--limit-address-space-mb after --events was refused'
[ "$(seen last)" = "$(mib "$lower")" ] ||
    fail "$lower after --events gave: $(seen last)"

# Zero sets no limit, so the child has what the composer has.
built none --limit-address-space-mb 0 || fail '--limit-address-space-mb 0 was refused'
[ "$(seen none)" = "$own" ] ||
    fail "0 gave '$(seen none)', expected what the composer has: '$own'"
(
    ulimit -v "$((cap * 1024))" || fail 'cannot cap address space'
    built capped || fail 'default under a capped composer failed'
    [ "$(seen capped)" = "$(mib "$cap")" ] || fail "default gave: $(seen capped)"
    built inherit --limit-address-space-mb 0 || fail '0 under a capped composer failed'
    [ "$(seen inherit)" = "$(mib "$cap")" ] || fail "0 gave: $(seen inherit)"
    built capped-low --limit-address-space-mb "$lower" || fail 'lower ceiling failed'
    [ "$(seen capped-low)" = "$(mib "$lower")" ] || fail "lower gave: $(seen capped-low)"

    status=0
    built over --limit-address-space-mb "$((cap + 1))" || status=$?
    [ "$status" -eq 3 ] || fail "above the inherited limit exited $status, expected 3"
    grep -Fq "RLIMIT_AS exceeds inherited hard limit $((cap * 1048576)) bytes" "$last_err" ||
        fail 'missing address-space limit or inherited byte count'
    [ ! -e "$root/over.cixpkg" ] || fail 'an artifact was written for a value above the inherited limit'
)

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
labels='lowered none'
[ "$hard" != unlimited ] || labels="raised $labels"
for label in $labels; do
    [ "$(fingerprint_of default)" = "$(fingerprint_of $label)" ] ||
        fail "the build fingerprint changed with the ceiling ($label)"
done
[ "$(fingerprint_of default)" = "$("$absolute_cbs" fingerprint "$root/recipe.cbs" --arch x86_64 | sed -n 's/^fingerprint //p')" ] ||
    fail 'cbs fingerprint disagrees with the build'

echo "limit option tests: PASS (defaults respect hard limits, explicit excess refused, 0 inherits, bad values refused, the fingerprint ignores it)"
