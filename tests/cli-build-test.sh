#!/bin/sh
set -eu

cbs=${1:?usage: cli-build-test.sh CBS}
http_server=${HTTP_SERVER:?HTTP_SERVER is required}
tests_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
temporary_dir=${TMPDIR:-/tmp}/cbs-cli-build-tests.$$
trap 'rm -rf -- "$temporary_dir"' EXIT HUP INT TERM
mkdir -p -- "$temporary_dir/workspace" "$temporary_dir/cache"
# Print captured errors before the exit trap removes them. A successful
# command must still have empty stderr.
run_clean() {
    label=$1
    shift
    err=$temporary_dir/$label.err
    status=0
    "$@" 2>"$err" || status=$?
    if [ "$status" -eq 0 ]; then
        [ -s "$err" ] || return 0
        status=1
        printf '%s: cbs %s wrote to stderr\n' "$label" "$2" >&2
    else
        printf '%s: cbs %s failed (exit %s)\n' "$label" "$2" "$status" >&2
    fi
    cat "$err" >&2
    if [ "$label" = fetch ] && [ -s "$temporary_dir/http.log" ]; then
        cat "$temporary_dir/http.log" >&2
    fi
    return "$status"
}

# Exercise the failure paths without adding noise to a passing run.
probe_build() {
    printf '%s\n' 'missing input' >&2
    return "$2"
}
probe=$temporary_dir/probe.log
printf '%s\n' 'server error' >"$temporary_dir/http.log"
result=0
run_clean fetch probe_build build 3 2>"$probe" || result=$?
test "$result" -eq 3
grep -qF 'fetch: cbs build failed' "$probe"
grep -qx 'missing input' "$probe"
grep -qx 'server error' "$probe"
rm -f "$temporary_dir/http.log"
result=0
run_clean probe probe_build build 0 2>"$probe" || result=$?
test "$result" -eq 1
grep -qx 'missing input' "$probe"
run_clean probe true build >"$probe" 2>&1
test ! -s "$probe"

version_output=$("$cbs" --version)
test "$version_output" != 'cbs unknown'
printf '%s\n' "$version_output" | grep -Eq '^cbs [0-9][0-9A-Za-z._-]*$'

artifact=$temporary_dir/standalone-smoke-x86_64-1.cixpkg
run_clean check "$cbs" check "$tests_dir/fixtures/standalone-smoke.cbs" \
    >"$temporary_dir/check.out"
run_clean explain "$cbs" explain "$tests_dir/fixtures/standalone-smoke.cbs" \
    >"$temporary_dir/explain.out"
grep -q 'execution plan' "$temporary_dir/explain.out"
grep -q 'build operations=' "$temporary_dir/explain.out"
run_clean explain-json "$cbs" explain "$tests_dir/fixtures/standalone-smoke.cbs" --json \
    >"$temporary_dir/explain.json"
grep -q '"phases"' "$temporary_dir/explain.json"
grep -q '"name":"build"' "$temporary_dir/explain.json"
grep -q '"name":"standalone-smoke"' "$temporary_dir/explain.json"
grep -q '"version":"1"' "$temporary_dir/explain.json"
grep -q '"release":1' "$temporary_dir/explain.json"
grep -q '"sources":\[\]' "$temporary_dir/explain.json"
grep -q '"requires":{}' "$temporary_dir/explain.json"
run_clean each "$cbs" explain "$tests_dir/fixtures/execution/each.cbs" --json \
    >"$temporary_dir/each.json"
grep -q '"name":"build","operations":24' "$temporary_dir/each.json"
grep -q '"name":"check","operations":10' "$temporary_dir/each.json"
printf '%s\n' 'package "broken" {' '}' >"$temporary_dir/broken.cbs"
if "$cbs" check "$temporary_dir/broken.cbs" --json \
    >"$temporary_dir/broken.out" 2>"$temporary_dir/broken.json"; then
    echo 'broken recipe unexpectedly passed' >&2
    exit 1
fi
grep -q '"code":"CPDL-E3001"' "$temporary_dir/broken.json"
run_clean build "$cbs" build "$tests_dir/fixtures/standalone-smoke.cbs" \
    --arch x86_64 --staged "$temporary_dir/workspace" \
    --output "$artifact" --cache "$temporary_dir/cache" \
    >"$temporary_dir/build.out"
grep -q '^built ' "$temporary_dir/build.out"
"$cbs" verify "$artifact" >"$temporary_dir/verify.out"
grep -q 'verified CIXPKG (identity=standalone-smoke-1-1-x86_64)' \
    "$temporary_dir/verify.out"
test -f "$temporary_dir/workspace/dest/usr/bin/hello"
"$cbs" extract "$artifact" --into "$temporary_dir/extracted" >/dev/null
test "$(cat "$temporary_dir/extracted/usr/bin/hello")" = 'hello from CBS'
test "$(stat -c '%a' "$temporary_dir/extracted/usr/bin/hello")" = 755

mkdir -p -- "$temporary_dir/repro-workspace" "$temporary_dir/repro-cache"
repro_artifact=$temporary_dir/repro-smoke-x86_64-1.cixpkg
run_clean repro "$cbs" build "$tests_dir/fixtures/standalone-smoke.cbs" \
    --arch x86_64 --staged "$temporary_dir/repro-workspace" \
    --output "$repro_artifact" --cache "$temporary_dir/repro-cache" \
    >"$temporary_dir/repro.out"
cmp -s "$artifact" "$repro_artifact"

mkdir -p -- "$temporary_dir/stage-only" "$temporary_dir/stage-cache"
run_clean stage "$cbs" build "$tests_dir/fixtures/standalone-smoke.cbs" \
    --staged "$temporary_dir/stage-only" --cache "$temporary_dir/stage-cache" \
    --arch=x86_64 \
    >"$temporary_dir/stage.out"
grep -q '^staged ' "$temporary_dir/stage.out"
test -f "$temporary_dir/stage-only/dest/usr/bin/hello"
test ! -e "$temporary_dir/stage-only/dest/.cbs-manifest"

cat >"$temporary_dir/identity-interpolation.cbs" <<'EOF'
package "identity-interpolation" {
    version "2.57.332"
    release 2
    format "cixpkg"
    build {
        write "${dest}/identity.txt" "${version}-${release}\n"
    }
}
EOF
mkdir -p -- "$temporary_dir/identity-workspace"
identity_artifact=$temporary_dir/identity-interpolation.cixpkg
run_clean identity "$cbs" build "$temporary_dir/identity-interpolation.cbs" \
    --arch x86_64 --staged "$temporary_dir/identity-workspace" \
    --output "$identity_artifact" \
    >"$temporary_dir/identity.out"
"$cbs" verify "$identity_artifact" >"$temporary_dir/identity-verify.out"
grep -q 'identity=identity-interpolation-2.57.332-2-x86_64' \
    "$temporary_dir/identity-verify.out"
test "$(cat "$temporary_dir/identity-workspace/dest/identity.txt")" = '2.57.332-2'

mkdir -p -- "$temporary_dir/server/payload"
printf 'fetched source\n' >"$temporary_dir/server/payload/source.txt"
tar -cf "$temporary_dir/server/payload.tar" -C "$temporary_dir/server/payload" .
digest=$(sha256sum "$temporary_dir/server/payload.tar" | awk '{print $1}')
printf '%s\n' \
    'package "fetch-smoke" {' \
    '    version "1"' \
    '    release 1' \
    '    format "cixpkg"' \
    '    sources {' \
    '        main "payload" {' \
    "            url \"http://127.0.0.1:$((18000 + ($$ % 1000)))/payload.tar\"" \
    "            sha256 \"$digest\"" \
    '        }' \
    '    }' \
    '    build {' \
    '        require file "${src}/payload/source.txt" {' \
    '            exists' \
    '            contains "fetched source"' \
    '        }' \
    '        write "${dest}/fetched.txt" "yes"' \
    '    }' \
    '}' >"$temporary_dir/fetch-smoke.cbs"
port=$((18000 + ($$ % 1000)))
"$http_server" "$port" "$temporary_dir/server/payload.tar" \
    >"$temporary_dir/http.log" 2>&1 &
server_pid=$!
trap 'kill "$server_pid" 2>/dev/null || true; rm -rf -- "$temporary_dir"' EXIT HUP INT TERM
sleep 1
mkdir -p -- "$temporary_dir/fetch-workspace" "$temporary_dir/fetch-cache"
fetch_artifact=$temporary_dir/fetch-smoke.cixpkg
run_clean fetch "$cbs" build "$temporary_dir/fetch-smoke.cbs" \
    --arch x86_64 --staged "$temporary_dir/fetch-workspace" \
    --output "$fetch_artifact" --cache "$temporary_dir/fetch-cache" \
    >"$temporary_dir/fetch.out"
test -f "$temporary_dir/fetch-cache/$digest"
"$cbs" verify "$fetch_artifact" >/dev/null

printf 'CLI build tests: PASS (build, package, verify)\n'
