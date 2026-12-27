#!/bin/sh
set -eu

# `lock "cargo"` (ADR-0041, #334): a recipe names the project's own Cargo.lock
# instead of copying it.  `cbs lock` answers with what the lock pins; the build
# reads it with the same code, takes each crate by checksum from the cache as a
# declared source is taken, unpacks it, and writes what cargo needs offline.
# Every crate here is a tiny tarball made on the spot, so nothing is fetched.
cbs=${1:?usage: lock-test.sh CBS}
root=$(mktemp -d "${TMPDIR:-/tmp}/cbs-lock.XXXXXX")
trap 'rm -rf -- "${root:?}"' EXIT HUP INT TERM
case $cbs in
    /*) absolute_cbs=$cbs ;;
    *) absolute_cbs=$(CDPATH= cd -- "$(dirname -- "$cbs")" && pwd)/$(basename -- "$cbs") ;;
esac
fail() {
    echo "lock: $1" >&2
    exit 1
}
sha() { sha256sum "$1" | cut -d' ' -f1; }

# A crate archive whose one top directory is $2 (default: its own name).
crate() {
    name=$1 top=${2:-$1}
    mkdir -p "$root/make/$top/src"
    printf '[package]\nname = "x"\n' >"$root/make/$top/Cargo.toml"
    printf 'pub fn f() {}\n' >"$root/make/$top/src/lib.rs"
    tar -C "$root/make" -czf "$root/$name.crate" "$top"
    rm -rf "$root/make"
}
crate serde-1.0.190
crate bzip2-sys-0.1.13+1.0.8
crate odd-2.0.0 other-dir-2.0.0
serde=$(sha "$root/serde-1.0.190.crate")
bzip=$(sha "$root/bzip2-sys-0.1.13+1.0.8.crate")
odd=$(sha "$root/odd-2.0.0.crate")
registry='registry+https://github.com/rust-lang/crates.io-index'

# The project's archive: a top directory, a lock on stdin after the project's own
# source-less package (a workspace member, which has no checksum and is skipped).
lock() {
    mkdir -p "$root/proj/proj-1.0"
    printf 'version = 3\n\n[[package]]\nname = "proj"\nversion = "1.0.0"\n' >"$root/proj/proj-1.0/Cargo.lock"
    cat >>"$root/proj/proj-1.0/Cargo.lock"
    tar -C "$root/proj" -czf "$root/proj.tar.gz" proj-1.0
    rm -rf "$root/proj"
}
# One [[package]] table: NAME VERSION SOURCE [CHECKSUM].
entry() {
    printf '\n[[package]]\nname = "%s"\nversion = "%s"\nsource = "%s"\n' "$1" "$2" "$3"
    if [ $# -ge 4 ]; then printf 'checksum = "%s"\n' "$4"; fi
}
good_lock() {
    { entry serde 1.0.190 "$registry" "$serde"; printf 'dependencies = [\n "bzip2-sys",\n]\n'
      entry bzip2-sys 0.1.13+1.0.8 "$registry" "$bzip"; } | lock
}
recipe() { # recipe NAME LOCK-DECLARATIONS...
    out=$1; shift
    project=$(sha "$root/proj.tar.gz")
    {
        printf '%s\n' 'package "proj" {' '    version "1.0"' '    release 1' '    format "cixpkg"' \
            '    sources {' '        main "proj" {' '            url "https://example.invalid/proj.tar.gz"' \
            "            sha256 \"$project\"" '        }' '    }'
        for line in "$@"; do printf '    %s\n' "$line"; done
        printf '%s\n' '    build {' '        mkdir "${dest}/usr"' '        write "${dest}/usr/ok" "ok\n"' '    }' '}'
    } >"$root/$out.cbs"
}
declare='lock "cargo" { source "proj" file "proj-${version}/Cargo.lock" into "${build}/vendor" }'

good_lock
recipe good "$declare"
"$absolute_cbs" check "$root/good.cbs" >/dev/null 2>&1 || fail 'the declaration does not validate'

# explain says a lock is declared, before any fetch and without the archive.
"$absolute_cbs" explain "$root/good.cbs" --json >"$root/explain.json"
grep -q '"locks":\[{"kind":"cargo","source":"proj","file":"proj-${version}/Cargo.lock","into":"build/vendor"}\]' \
    "$root/explain.json" || fail 'explain does not report the lock'
recipe none
"$absolute_cbs" explain "$root/none.cbs" --json | grep -q '"locks":\[\]' || fail 'explain without a lock must give an empty array'

# `cbs lock` answers with the crates, sorted, with the checksum's kind, the urls
# (https only), and the place; the project's own package, with no source, is skipped.
"$absolute_cbs" lock "$root/good.cbs" --source "proj=$root/proj.tar.gz" --json >"$root/answer.json" ||
    fail 'cbs lock refused a good lock'
grep -q '"schema":"cbs.lock/v1"' "$root/answer.json" || fail 'the schema is not cbs.lock/v1'
grep -q "\"name\":\"serde-1.0.190\",\"origin\":\"registry\",\"urls\":\[\"https://static.crates.io/crates/serde/serde-1.0.190.crate\",\"https://crates.io/api/v1/crates/serde/1.0.190/download\"\],\"checksum\":{\"kind\":\"sha256\",\"value\":\"$serde\"},\"place\":\"serde-1.0.190\"" \
    "$root/answer.json" || fail "the serde entry is wrong: $(cat "$root/answer.json")"
grep -q 'bzip2-sys-0.1.13+1.0.8' "$root/answer.json" || fail 'a version with a plus was lost'
grep -q 'crates/bzip2-sys/0.1.13%2B1.0.8/download' "$root/answer.json" || fail 'the API url did not escape the plus'
if grep -q '"name":"proj-' "$root/answer.json"; then fail 'the project'"'"'s own package was listed'; fi
[ "$(grep -o '"name":' "$root/answer.json" | wc -l)" -eq 2 ] || fail 'expected exactly two entries'
first=$(grep -o '"name":"[^"]*"' "$root/answer.json" | head -1)
[ "$first" = '"name":"bzip2-sys-0.1.13+1.0.8"' ] || fail "entries are not sorted by name (first is $first)"
# The archive is read by content: a name that ends in .src works the same.
cp "$root/proj.tar.gz" "$root/proj.src"
"$absolute_cbs" lock "$root/good.cbs" --source "proj=$root/proj.src" >/dev/null || fail 'an archive named .src was refused'

# A refusal names the dependency first, exits 3, and prints no answer.
refuse() { # refuse LABEL EXPECTED-TEXT  (the lock body is on stdin)
    label=$1 expected=$2
    lock
    status=0
    "$absolute_cbs" lock "$root/good.cbs" --source "proj=$root/proj.tar.gz" >"$root/$label.out" 2>"$root/$label.err" || status=$?
    [ "$status" -eq 3 ] || fail "$label: exited $status, expected 3"
    [ ! -s "$root/$label.out" ] || fail "$label: printed an answer for a refused lock"
    grep -qF 'CBS-E1027' "$root/$label.err" || fail "$label: expected CBS-E1027: $(cat "$root/$label.err")"
    grep -qF -- "$expected" "$root/$label.err" || fail "$label: the refusal lacks '$expected': $(cat "$root/$label.err")"
}
entry gitdep 1.0.0 'git+https://example.invalid/g.git?rev=abc#abc' "$serde" |
    refuse git 'dependency `gitdep`: is a git dependency (https://example.invalid/g.git?rev=abc#abc)'
entry other 1.0.0 'registry+https://example.invalid/index' "$serde" |
    refuse registry 'dependency `other`: comes from a registry other than crates.io'
entry nosum 1.0.0 "$registry" | refuse nochecksum 'dependency `nosum`: has no checksum'
entry shortsum 1.0.0 "$registry" abc | refuse shortsum 'dependency `shortsum`: has a checksum that is not 64 lowercase hex'
entry upper 1.0.0 "$registry" "$(printf %s "$serde" | tr a-f A-F)" | refuse uppersum 'dependency `upper`: has a checksum'
entry 'bad/name' 1.0.0 "$registry" "$serde" | refuse badname 'dependency `bad/name`: is not a crate name cargo allows'
entry badver '../1' "$registry" "$serde" | refuse badversion 'dependency `badver`: has a version that is not a plain semver string'

# The limits are in src/lock.c: valid_crate_name and valid_crate_version each
# refuse a length over 64. Both sides are tried, 64 passes and 65 is refused, so
# a limit moved to 63 fails the passing row and one moved to 65 fails the
# refusal. The 65th character is a valid digit, so only the length is tested.
accept() {
    entry "$1" "$2" "$registry" "$serde" | lock
    "$absolute_cbs" lock "$root/good.cbs" --source "proj=$root/proj.tar.gz" --json >"$root/answer.json" ||
        fail "cbs lock refused $1-$2"
    grep -qF "\"name\":\"$1-$2\"" "$root/answer.json" || fail "cbs lock lost $1-$2"
}
name64=$(printf 'c%063d' 0)
version64=$(printf '1.0.0+%058d' 0)
accept "$name64" 1.0.0
entry "${name64}0" 1.0.0 "$registry" "$serde" |
    refuse name65 "dependency \`${name64}0\`: is not a crate name cargo allows"
accept longver "$version64"
entry longver "${version64}0" "$registry" "$serde" |
    refuse version65 'dependency `longver`: has a version that is not a plain semver string'

{ entry twice 1.0.0 "$registry" "$serde"; entry twice 1.0.0 "$registry" "$bzip"; } |
    refuse duplicate 'dependency `twice`: is pinned twice at version 1.0.0'
{ i=0; while [ $i -lt 8193 ]; do entry "c$i" 1.0.0 "$registry" "$serde"; i=$((i + 1)); done; } |
    refuse toomany 'the lock pins more than 8192 crates'

# The build: each crate is taken by checksum from the cache, as a declared source
# is, unpacked, given the checksum file cargo wants, and the configuration written.
good_lock
recipe good "$declare"
mkdir "$root/cache" "$root/ws"
cp "$root/proj.tar.gz" "$root/cache/$project"
cp "$root/serde-1.0.190.crate" "$root/cache/$serde"
cp "$root/bzip2-sys-0.1.13+1.0.8.crate" "$root/cache/$bzip"
# The recipe's build reads the vendored tree, so the test sees what cargo would.
project=$(sha "$root/proj.tar.gz")
{
    printf '%s\n' 'package "proj" {' '    version "1.0"' '    release 1' '    format "cixpkg"' \
        '    sources {' '        main "proj" {' '            url "https://example.invalid/proj.tar.gz"' \
        "            sha256 \"$project\"" '        }' '    }' "    $declare" \
        '    build {' '        mkdir "${dest}/usr"' \
        '        copy "${build}/vendor/serde-1.0.190/Cargo.toml" to "${dest}/usr/serde.toml"' \
        '        copy "${build}/vendor/bzip2-sys-0.1.13+1.0.8/src/lib.rs" to "${dest}/usr/lib.rs"' \
        '        copy "${build}/vendor/serde-1.0.190/.cargo-checksum.json" to "${dest}/usr/checksum.json"' \
        '        copy "${build}/vendor.config.toml" to "${dest}/usr/config.toml"' '    }' '}'
} >"$root/real.cbs"
"$absolute_cbs" build "$root/real.cbs" --arch x86_64 --staged "$root/ws" --cache "$root/cache" \
    --output "$root/real.cixpkg" >"$root/real.out" 2>"$root/real.err" || fail "the build failed: $(cat "$root/real.err")"
"$absolute_cbs" verify "$root/real.cixpkg" >/dev/null || fail 'the artifact does not verify'
"$absolute_cbs" extract "$root/real.cixpkg" --into "$root/out" >/dev/null || fail 'the artifact does not extract'
[ "$(cat "$root/out/usr/checksum.json")" = "{\"files\":{},\"package\":\"$serde\"}" ] ||
    fail "the .cargo-checksum.json is wrong: $(cat "$root/out/usr/checksum.json")"
grep -q '^\[net\]$' "$root/out/usr/config.toml" && grep -q '^offline = true$' "$root/out/usr/config.toml" ||
    fail 'the configuration does not set [net] offline = true'
grep -q 'replace-with = "vendored-sources"' "$root/out/usr/config.toml" || fail 'the configuration does not replace crates-io'
grep -q "^directory = \"$root/ws/build/vendor\"\$" "$root/out/usr/config.toml" || fail "the configuration names the wrong directory: $(cat "$root/out/usr/config.toml")"
# The manifest records each resolved crate beside the declared sources.
"$absolute_cbs" list "$root/real.cixpkg" >"$root/real.list"
grep -qF "metadata lock-source serde-1.0.190 https://static.crates.io/crates/serde/serde-1.0.190.crate sha256:$serde" "$root/real.list" ||
    fail "the manifest does not record serde: $(grep lock-source "$root/real.list")"
[ "$(grep -c '^metadata lock-source ' "$root/real.list")" -eq 2 ] || fail 'the manifest does not record every resolved crate'

# A crate whose top directory is not its own name is refused.
{ entry odd 2.0.0 "$registry" "$odd"; } | lock
recipe odd "$declare"
mkdir "$root/ws-odd"
cp "$root/proj.tar.gz" "$root/cache/$project"
cp "$root/odd-2.0.0.crate" "$root/cache/$odd"
status=0
"$absolute_cbs" build "$root/odd.cbs" --arch x86_64 --staged "$root/ws-odd" --cache "$root/cache" \
    --output "$root/odd.cixpkg" >/dev/null 2>"$root/odd.err" || status=$?
[ "$status" -eq 3 ] || fail "a crate with the wrong top directory exited $status"
grep -q 'crate odd-2.0.0 must unpack to one top directory named odd-2.0.0' "$root/odd.err" || fail "the wrong top directory is not named: $(head -2 "$root/odd.err")"

echo 'lock: PASS (explain reports locks; cbs lock lists sorted crates with checksum kind and https urls and skips the project itself; every refusal names the dependency first, exits 3 and prints nothing; the build takes crates by checksum from the cache, unpacks them, writes .cargo-checksum.json and the offline configuration, and refuses a crate with the wrong top directory)'
