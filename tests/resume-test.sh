#!/bin/sh
set -eu

# A build that failed late could only be repeated from the start, and the start
# extracts the main source again over the tree the failed run kept, which is
# refused (CPDL-E6001 over a symlink the first extraction made, CPDL-E4006 for
# an existing `extract` destination), so a multi-hour build was rerun to fix a
# one-line install gate (#329).  `--from-phase PHASE` continues in the same
# workspace: the sources are verified but not extracted, and the phases before
# PHASE are not run.
#
# What ran is read from the phase events the build itself emits, and what was
# kept from the workspace, not from what the option parser stored.
cbs=${1:?usage: resume-test.sh CBS}
root=$(mktemp -d "${TMPDIR:-/tmp}/cbs-resume.XXXXXX")
trap 'rm -rf -- "${root:?}"' EXIT HUP INT TERM
case $cbs in
    /*) absolute_cbs=$cbs ;;
    *) absolute_cbs=$(CDPATH= cd -- "$(dirname -- "$cbs")" && pwd)/$(basename -- "$cbs") ;;
esac

last_err=
fail() {
    echo "resume: $1" >&2
    [ -z "$last_err" ] || [ ! -s "$last_err" ] || sed 's/^/resume:   | /' "$last_err" >&2
    exit 1
}

# The main source is served from the cache by its digest, so nothing is
# fetched and the test needs no network.
mkdir "$root/cache" "$root/tree" "$root/ws"
printf 'from the source\n' >"$root/tree/hello.txt"
ln -s hello.txt "$root/tree/link"
# The shape of the clang failure: a symlink two directories down (CUDA-symlinks
# /usr/bin/ptxas), which extracting again over the kept tree crosses.
mkdir -p "$root/tree/inputs/usr/bin"
ln -s ../../../hello.txt "$root/tree/inputs/usr/bin/ptxas"
tar -C "$root/tree" -cf "$root/source.tar" hello.txt link inputs
digest=$(sha256sum "$root/source.tar" | cut -d' ' -f1)
cp "$root/source.tar" "$root/cache/$digest"
# A second source with another digest, for a recipe whose source changed.
printf 'another source\n' >"$root/tree/hello.txt"
tar -C "$root/tree" -cf "$root/other.tar" hello.txt
other=$(sha256sum "$root/other.tar" | cut -d' ' -f1)
cp "$root/other.tar" "$root/cache/$other"

# recipe FILE INSTALL-CONTENT [BUILD-CONTENT [DIGEST]]: `build` leaves a stamp in
# the build tree, and `install` needs it, so a resumed install proves the build
# tree was kept.
recipe() {
    build_content=${3:-built}
    source_digest=${4:-$digest}
    cat >"$1" <<EOF
package "resume" {
    version "1"
    release 1
    format "cixpkg"
    sources {
        main "example" {
            url "https://example.invalid/example.tar"
            sha256 "$source_digest"
        }
    }
    build {
        write "\${build}/stamp" "$build_content\n"
    }
    check {
        require file "\${dest}/stamp" { exists }
    }
    install {
        $2
    }
}
EOF
}
recipe "$root/broken.cbs" 'require file "${dest}/never" { exists }'
recipe "$root/fixed.cbs" 'mkdir "${dest}" parents copy "${build}/stamp" to "${dest}/stamp"'

# run LABEL RECIPE [OPTION...] -> exit status in $status, events in LABEL.events
run() {
    label=$1 recipe_file=$2
    shift 2
    last_err=$root/$label.err
    status=0
    "$absolute_cbs" build "$recipe_file" --arch x86_64 --staged "$root/ws" \
        --cache "$root/cache" --output "$root/$label.cixpkg" \
        --events-file "$root/$label.events" "$@" >/dev/null 2>"$last_err" || status=$?
}
began() { grep -c "\"phase\":\"$2\"" "$root/$1.events" || true; }

# The first run fails in install, after extraction and the build phase.
run first "$root/broken.cbs"
[ "$status" -eq 3 ] || fail "the failing install exited $status, expected 3"
[ "$(began first build)" -ne 0 ] || fail 'the first run did not run build'
[ -e "$root/ws/build/stamp" ] || fail 'the first run kept no build tree'
[ -e "$root/ws/src/example" ] || fail 'the first run extracted no source'
[ ! -e "$root/first.cixpkg" ] || fail 'a failed build wrote an artifact'

# Control: starting over in that workspace is refused, which is the defect.
run again "$root/fixed.cbs"
[ "$status" -ne 0 ] || fail 'a whole build over the kept workspace succeeded, so the test proves nothing'

# Resumed at install under the corrected recipe.
run resumed "$root/fixed.cbs" --from-phase install
[ "$status" -eq 0 ] || fail "--from-phase install exited $status"
[ "$(began resumed build)" -eq 0 ] || fail 'a resumed build ran the build phase again'
[ "$(began resumed install)" -ne 0 ] || fail 'a resumed build did not run install'
[ "$(began resumed check)" -ne 0 ] || fail 'a resumed install did not run check after it'
[ -s "$root/resumed.cixpkg" ] || fail 'the resumed build wrote no artifact'
"$absolute_cbs" extract "$root/resumed.cixpkg" --into "$root/out" >/dev/null ||
    fail 'the resumed artifact does not extract'
[ "$(cat "$root/out/stamp")" = built ] || fail 'the artifact does not carry what build left'

# Both spellings, and the last phase on its own.
# The recipe is the first run's, whose install is what the workspace recorded;
# the staged stamp is the resumed install's.
run equals "$root/broken.cbs" --from-phase=check
[ "$status" -eq 0 ] || fail "--from-phase=check exited $status"
[ "$(began equals install)" -eq 0 ] || fail 'resuming at check ran install'
[ "$(began equals check)" -ne 0 ] || fail 'resuming at check did not run check'

# A phase the recipe does not declare is refused before anything runs, and so is
# a name that is no phase at all.
for bad in prepare nonsense; do
    run "bad-$bad" "$root/fixed.cbs" --from-phase "$bad"
    [ "$status" -eq 3 ] || fail "--from-phase $bad exited $status, expected 3"
    grep -q 'declares no phase' "$last_err" || fail "--from-phase $bad was not refused by name"
    [ ! -e "$root/bad-$bad.cixpkg" ] || fail "--from-phase $bad wrote an artifact"
done

# A recipe whose earlier phase changed is refused with the phase named, and so
# is one whose source changed, and a workspace nothing was recorded in.
recipe "$root/other-build.cbs" 'mkdir "${dest}" parents copy "${build}/stamp" to "${dest}/stamp"' rebuilt
run earlier "$root/other-build.cbs" --from-phase install
[ "$status" -eq 3 ] || fail "a changed earlier phase exited $status, expected 3"
grep -q 'a phase before `install` differs' "$last_err" || fail 'a changed earlier phase was not refused by name'
[ ! -e "$root/earlier.cixpkg" ] || fail 'a changed earlier phase wrote an artifact'
recipe "$root/other-source.cbs" 'mkdir "${dest}" parents copy "${build}/stamp" to "${dest}/stamp"' built "$other"
run changed-source "$root/other-source.cbs" --from-phase install
[ "$status" -eq 3 ] || fail "a changed source exited $status, expected 3"
grep -q 'a source differs' "$last_err" || fail 'a changed source was not refused by name'
mkdir "$root/empty"
last_err=$root/empty.err
status=0
"$absolute_cbs" build "$root/fixed.cbs" --arch x86_64 --staged "$root/empty" --cache "$root/cache" \
    --output "$root/empty.cixpkg" --from-phase install >/dev/null 2>"$last_err" || status=$?
[ "$status" -eq 3 ] || fail "a workspace with no record exited $status, expected 3"
grep -q 'no record' "$last_err" || fail 'a workspace with no record was not refused by name'

# A resumed build still verifies its source against the recipe's digest.
printf 'tampered' >"$root/cache/$digest"
run tampered "$root/fixed.cbs" --from-phase install
[ "$status" -ne 0 ] || fail 'a resumed build accepted a source that fails its digest'

# In last position, where an option the parser does not assign would fall into
# its --events catch-all.
last_err=$root/last.err
status=0
"$absolute_cbs" build "$root/fixed.cbs" --arch x86_64 --staged "$root/ws" --cache "$root/cache" \
    --output "$root/last.cixpkg" --events jsonl --from-phase nonsense >/dev/null 2>"$last_err" || status=$?
grep -q 'declares no phase' "$last_err" || fail '--from-phase after --events was parsed as something else'

echo 'resume test: PASS (a failed build continues from its phase in the kept workspace, the sources are verified and not extracted again, check still follows install, an undeclared phase, a changed earlier phase, a changed source and an unrecorded workspace are refused)'
