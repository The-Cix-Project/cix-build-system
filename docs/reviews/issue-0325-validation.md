# Issue #325 validation: limit-option-test.sh fails when the test itself runs under an inherited hard address-space limit (a recipe check phase)

Reported by cix on 2026-11-29: the recipe for CBS (`cbs@v0.1.136-2`) runs `make
check`, and it failed in two Cix build images at `tests/limit-option-test.sh`
(`make FAILED (exit 2)`), after every earlier suite passed. The only other output
was `grep: warning: stray \ before -`.

## What went wrong

Not the engine: the test. A recipe's `check` phase is a child of `cbs`, and `cbs`
gives every child the 8 GiB address-space default as a **hard** limit. A hard limit
cannot be raised by a process without `CAP_SYS_RESOURCE`, so inside it
`--limit-address-space-mb 16384` cannot work, and the command exits 125. That is
exactly the behaviour #324 recorded as a limitation for a value above an inherited
cap, and the test asserted the opposite. It passed in my gate and again in the
tagged-clone gate because both ran uncapped, which is the one way the suite had
never been run and the way cix runs it. The failure also printed nothing from the
build, so the cause was invisible from the outside.

Reproduced by running the committed test under `ulimit -v 8388608`:

```text
limit option: --limit-address-space-mb 16384 was refused
```

## Fix

- The test reads its own hard limit. Uncapped, it asserts what it did. Capped at 8
  GiB or more, it asserts that a value above the cap is **refused** with no
  artifact, and that lowering still works. Capped below the 8 GiB default, even the
  default cannot be applied, so there is nothing to assert and it prints `SKIP`
  and exits 0, as `upstream-smoke-test.sh` does.
- The fingerprint loop names only the builds that were made.
- When an assertion fails the test prints what the last build printed. This test
  also runs where nobody can attach a debugger.
- `tests/docs-contract-test.sh` line 85 used `grep -oE '\-\-[a-z][a-z-]+'`; an escaped
  dash in an extended regular expression is a stray backslash that newer GNU grep
  warns about and, in some versions, treats differently. It is `grep -oE -e
  '--[a-z][a-z-]+'`, and extracts the same options.
- **The gate is run under the cap.** The whole suite, `sh -c 'ulimit -v 8388608; make
  -o version-check test'`, passes, which is how cix's `check` phase runs it, and the
  release guide and `CLAUDE.md` now say to do it before a release. No other test
  was fragile in the same way.

## Not done

- v0.1.136 is tagged and carries the broken test; it cannot be corrected in place,
  so the correction is v0.1.137, which changes no engine behaviour.
- The run here is under `ulimit -v`, in this user's session. Cix's build container
  also runs as root with its own mounts and a different `grep`; the capped run
  reproduces the cause cix named, and I cannot rule out a second difference there.
- A request above an inherited hard cap still fails with `process exited with
  status 125` and no explanation. #324 recorded it and this does not change it.
