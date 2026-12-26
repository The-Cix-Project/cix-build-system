# ADR-0008: CBS command surface

- Status: Accepted
- Date: 2026-08-28

## Current implementation note (v0.1.140)

This historical command-surface proposal is not the current CLI contract.
`cbs --help` currently exposes `check`/`validate`, `explain`, `build`,
`package`, `fingerprint`, `doctor`, `inspect`, `verify`, `extract`, `list`,
`diff`, `lock` and `revise`, plus `--version`, `--help` and `--capabilities`. It does
**not** expose `install`: artifact installation and image transactions remain
cixd responsibilities. An earlier version of this note said `package` was not
exposed either; that was wrong — `cbs package ROOT --name … --output FILE`
packages a tree a caller assembled. The current command examples are
maintained in the user manual and the standalone runbook.

Exit statuses are as this ADR fixes them: 0 success, 2 invocation error, 3
definition/operation failure, 4 artifact verification failure. Where a build's
event stream is written is an invocation concern and not part of this surface:
`--events` selects the standard-error reporter, while `--events-fd` and
`--events-file` name an independent JSONL destination (issue #282).

Options added to the surface since, each an invocation concern rather than a
change to the decision above:

- `build --output-dir DIR` writes one canonically named CIXPKG per declared
  `output` instead of one artifact at a named path, and `--output FILE` is
  refused when a recipe declares several (#299, ADR-0038, v0.1.119).
- `fingerprint --finalize-command CMD` (#303, v0.1.123), and
  `fingerprint --prune-policy FILE` and `fingerprint --firmware-root DIR`
  (#305, v0.1.124). All three already existed on `build` and all three enter
  the build key, so the verb could not predict a build that used them. Every
  input in the key can now be given to the verb.
- `build --jobs N` binds `${jobs}` to a positive integer, used exactly as given
  and not capped by what CBS detects; unset, CBS derives it from the cgroup v2
  `cpu.max` quota and the CPU affinity mask (#320, v0.1.134). It is `build` only:
  `${jobs}` is policy and not an input, so it is not in the build key and
  `fingerprint` and `doctor`, which have no use for it, refuse it with
  `CBS-E1001`. A value that is not a positive integer is `CBS-E1025`, exit 2.
- `build --limit-address-space-mb N` sets the address-space ceiling of every
  recipe command to N MiB, and `0` sets none, so a command inherits what CBS has;
  unset keeps the 8192 MiB default (#324). It is `build` only and not in the build
  key, like `--jobs`. A value that is not a non-negative integer is `CBS-E1026`,
  exit 2.
- `lock RECIPE --source NAME=ARCHIVE [--source …] [--json]` reads the lockfiles
  the recipe declares with `lock` out of verified archives and prints what they
  pin as `cbs.lock/v1` JSON (ADR-0041, #334). It writes nothing and fetches
  nothing; a refused lock is `CBS-E1027`, exit 3, with the dependency named first
  and nothing on stdout; a missing or unknown `--source` is `CBS-E1001`, exit 2.
- `build --from-phase PHASE` continues a failed build in its own workspace
  (#329): sources are verified but not extracted again, phases before PHASE do
  not run, and `check` still follows `install`. A phase the recipe does not
  declare is refused with exit 3, and so is a workspace whose `progress`
  record lacks, or differs in, a source or a phase before PHASE. It is `build` only and not in the build key.

CBS exposes six operations through one internal API and a thin CLI: `check`
(parse/validate), `build` (produce staged tree), `package` (emit CIXPKG),
`install` (request cixd transaction), `inspect` (read metadata), and `verify`
(verify artifact digest/manifest). Exit 0 means success; exit 2 is invocation
error; exit 3 is definition/operation failure; exit 4 is artifact verification
failure.

`inspect` and `verify` accept an artifact alone and never require a CPDL
definition or execute recipe phases. `install` prefers a verified artifact; a
build fallback is permitted only when the caller's explicit policy allows it.
CBS does not choose host policy.

The CLI remains a thin adapter because cixd owns optional sandbox creation and
image transactions. Standalone CBS owns its approved libcurl source transport;
when cixd is present, it may supply the fetch-service callback instead. No REST
or daemon implementation is introduced in CBS.
