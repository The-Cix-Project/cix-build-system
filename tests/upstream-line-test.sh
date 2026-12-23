#!/bin/sh
set -eu

# `upstream` gained a provider name and a parameter (#332): `http-index`, for a
# project whose releases are the files in a web directory, and `line "TEXT"`,
# the release line a package stays on.  CBS does no discovery, so the provider is
# only a name; the line is a promise about the recipe's own version, which is what
# makes it checkable here.  cixd reads both from `cbs explain` and a composer
# revises recipes with `cbs revise`, so each of those is asserted with the
# validator: a line is kept by a revision, and a version off it is refused by one.
cbs=${1:?usage: upstream-line-test.sh CBS}
root=$(mktemp -d "${TMPDIR:-/tmp}/cbs-upstream-line.XXXXXX")
trap 'rm -rf -- "${root:?}"' EXIT HUP INT TERM
case $cbs in
    /*) absolute_cbs=$cbs ;;
    *) absolute_cbs=$(CDPATH= cd -- "$(dirname -- "$cbs")" && pwd)/$(basename -- "$cbs") ;;
esac
fail() {
    echo "upstream line: $1" >&2
    exit 1
}
digest=0000000000000000000000000000000000000000000000000000000000000000

# recipe FILE VERSION PROVIDER LINE-DECLARATION
recipe() {
    printf '%s\n' 'package "p" {' "    version \"$2\"" '    release 1' \
        '    format "cixpkg"' "    upstream \"$3\" {" "        $4" \
        '        source "https://example.test/p-{version}.tar.gz"' \
        '        verify origin' '    }' '    sources {' '        main "p" {' \
        "            url \"https://example.test/p-$2.tar.gz\"" \
        "            sha256 \"$digest\"" '        }' '    }' \
        '    build { write "${dest}/x" "x" }' '}' >"$1"
}
# valid VERSION LINE: accepted.   refused VERSION LINE CODE FRAGMENT: refused.
valid() {
    recipe "$root/v.cbs" "$1" http-index "line \"$2\""
    "$absolute_cbs" validate "$root/v.cbs" >"$root/v.out" 2>&1 ||
        fail "version '$1' on line '$2' was refused: $(head -1 "$root/v.out")"
}
refused() {
    recipe "$root/r.cbs" "$1" http-index "line \"$2\""
    if "$absolute_cbs" validate "$root/r.cbs" >"$root/r.out" 2>&1; then
        fail "version '$1' with line '$2' was accepted"
    fi
    grep -q "$3" "$root/r.out" && grep -q "$4" "$root/r.out" ||
        fail "version '$1' with line '$2' was refused for the wrong reason: $(head -1 "$root/r.out")"
}

# The provider name: accepted in a block, and the line is not special to it.
recipe "$root/p.cbs" 1.0 http-index 'line "1"'
"$absolute_cbs" validate "$root/p.cbs" >/dev/null 2>&1 || fail 'the http-index provider was refused'
recipe "$root/g.cbs" 1.0 gnu 'line "1"'
"$absolute_cbs" validate "$root/g.cbs" >/dev/null 2>&1 || fail 'a line was refused on another provider'
# Bare, it has no defaults to stand on, so it needs its block like gnu does.
printf '%s\n' 'package "p" {' '    version "1"' '    release 1' '    format "cixpkg"' \
    '    upstream "http-index"' '    build { write "${dest}/x" "x" }' '}' >"$root/bare.cbs"
if "$absolute_cbs" validate "$root/bare.cbs" >/dev/null 2>&1; then
    fail 'a bare http-index declaration was accepted'
fi
recipe "$root/u.cbs" 1.0 nonesuch 'line "1"'
grep -q . "$root/u.cbs"
if "$absolute_cbs" validate "$root/u.cbs" >"$root/u.out" 2>&1; then fail 'an unknown provider was accepted'; fi
grep -q 'CPDL-E3006' "$root/u.out" || fail 'an unknown provider was not refused with CPDL-E3006'

# The version is on the line when it equals it, or starts with it followed by
# something that is not a digit; one leading v is ignored.
for pair in '10.4p1|10' '3.13.18|3.13' '3.13|3.13' 'v3.13.1|3.13' '10|10' '1.0|1' \
            '3.13rc1|3.13' '2.5.1|any' '1.2.3|1.2.3' '1.2.3.4|1.2.3'; do
    valid "${pair%|*}" "${pair#*|}"
done
for pair in '3.130.1|3.13' '3.14.0|3.13' '10|1' '11.0|10' '3.1|3.13' '1.2.34|1.2.3'; do
    refused "${pair%|*}" "${pair#*|}" CPDL-E3004 'package version is not on the declared upstream line'
done

# What is a line: `any`, or one to three dot-separated numbers.
for bad in '' '3.' '.3' '3..13' '1.2.3.4' 'v3' 'stable' ' 3' '3 ' 'Any' '-1' '3.x'; do
    refused 3.13 "$bad" CPDL-E3004 'upstream line must be any or one to three dot-separated numbers'
done
recipe "$root/d.cbs" 3.13 http-index 'line "3.13"
        line "3"'
if "$absolute_cbs" validate "$root/d.cbs" >"$root/d.out" 2>&1; then fail 'two lines were accepted'; fi
grep -q 'CPDL-E3002' "$root/d.out" && grep -q 'at most one line' "$root/d.out" ||
    fail 'two lines were not refused as a duplicate'

# explain reports the line beside tag and source, and omits it when there is none,
# so a consumer that predates it sees the object it always saw.
recipe "$root/e.cbs" 10.4p1 http-index 'line "10"'
"$absolute_cbs" explain "$root/e.cbs" --json | grep -q '"source":"https://example.test/p-{version}.tar.gz","line":"10","verify":' ||
    fail 'explain does not report the line beside source'
recipe "$root/n.cbs" 10.4p1 http-index ''
if "$absolute_cbs" explain "$root/n.cbs" --json | grep -q '"line"'; then
    fail 'explain reports a line the recipe does not declare'
fi
"$absolute_cbs" explain "$root/n.cbs" --json | grep -q '"provider":"http-index"' ||
    fail 'explain does not report the http-index provider'

# revise keeps the line and changes only what it was told to, and a version off
# the line is refused the way validation refuses it, writing nothing.
sha=1111111111111111111111111111111111111111111111111111111111111111
"$absolute_cbs" revise "$root/e.cbs" --set version=10.5p1 \
    --set source.main.url=https://example.test/p-10.5p1.tar.gz \
    --set source.main.sha256=$sha --output "$root/on.cbs" >/dev/null 2>&1 ||
    fail 'a revision to a version on the line was refused'
grep -q 'line "10"' "$root/on.cbs" || fail 'revise dropped the line'
grep -q 'version "10.5p1"' "$root/on.cbs" || fail 'revise did not change the version'
status=0
"$absolute_cbs" revise "$root/e.cbs" --set version=11.0 \
    --set source.main.url=https://example.test/p-11.0.tar.gz \
    --set source.main.sha256=$sha --output "$root/off.cbs" >"$root/off.out" 2>&1 || status=$?
[ "$status" -eq 3 ] || fail "a revision off the line exited $status, expected 3"
[ ! -e "$root/off.cbs" ] || fail 'a revision off the line wrote its output'
grep -q 'package version is not on the declared upstream line' "$root/off.out" ||
    fail 'a revision off the line was not refused for the line'

echo 'upstream line tests: PASS (http-index accepted, the line rules in a table of versions and lines, explain reports or omits it, revise keeps it and refuses a version off it)'
