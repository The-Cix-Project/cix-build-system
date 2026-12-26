# CBS — Cix Build System

CBS is a standalone C engine that lexes, parses, validates and executes **CPDL**
recipes (`.cbs` files) and emits verified **CIXPKG v2** artifacts. It is built
with TCC, links only libarchive/libzstd/libdl, and never hands recipe text to a
shell.

Current release is the first line of `VERSION`; `main` may sit a docs commit
ahead of the tag.
Language contract: CPDL 1.0. Artifact contract: CIXPKG v2.

## Scope: what lives here and what does not

This repo is **only** the build engine. `cixd` — the daemon that owns
containers, sandboxing, image transactions, repository publication, signing-key
lifecycle, package-graph resolution, and the authoritative recipe corpus — is a
**separate repository that is not present here**. Those capabilities appear here
only as callback seams (`src/api.c`, `src/sandbox.c`, `src/service.c`,
`src/signature.c`, each a few lines long). Never describe cixd-owned behavior as
a CBS feature. `docs/repository-status.md` is the authority on that boundary.

> `/home/osakka/CLAUDE.md` used to document an unrelated agent-orchestration
> platform (`ccmf`/`aiwmd`, `ccmf_client`, worker registration, port 8085). It no
> longer exists (checked 2026-12-23). If it ever returns, **ignore it while working
> in this repo**: nothing in it applies here and its commands are not to be run.

### The real recipe corpus is next door

`docs/` describes the authoritative corpus as external, and it is — but it is
checked out on this machine at **`/home/osakka/cix-recipes`** (its own repo,
split from `cix#505` on 2026-09-21), under `recipes/package/`,
`recipes/image/`, `recipes/deployment/`, named `<name>@<version>.<ext>`.

It is large and it moves fast: past two thousand definitions across a couple of
hundred packages, with no shell recipes left, and all of it validates against
this engine. **No exact count lives in this file**, because the figure changed
five times in one day and every hand-written copy went stale; the dated figures
are in `docs/release-notes.md` (Verification) and the native-helper review log,
where being dated is the point. Two facts the design leans on were true when
last measured (2026-11-16) and are worth re-checking before you rely on them: no
recipe declares `tools` (#300), and `output` is in real use, no longer a single
package's: 17 packages and 80 definitions declared one, `cix` the most, and
`requires` inside an output was the item in practical use. The corpus is the
fastest real-world regression check for any CPDL or validator change, far
broader than the single `recipes/zstd.cbs` fixture shipped here.

Measure at `origin/main`, not in that working tree: cixd commits to it, so a
`git pull` there can race a write-back, and the checkout can sit behind. The
procedure is the release guide's step 3, which is the one copy and the one that
has been extracted and run; it fetches and extracts read-only rather than
pulling. Don't keep a second spelling of it here.

When grepping the corpus for an operation keyword, anchor it: `remove` contains
`move`, so `grep "move.*allow_failure"` returns every `remove … allow_failure`
line. Use `grep -E '^[[:space:]]*move[[:space:]]'`.

No `cixd` checkout exists on this machine. `/home/osakka/cix-cache` is a
different project, not a CBS source cache.

## Commands

```sh
make                 # version-check + ./cbs + libcbs.a     (TCC only)
make -j1 test        # the full gate: 60 test groups, offline-clean
sh tests/box         # the test box's one command: the gate three ways (umask 0002, 8 GiB cap, umask 022), fails on any unlisted SKIP
make clean
make install PREFIX=/usr/local   # cbs, libcbs.a, cbs/cbs.h, cbs.pc
```

`make test` is **fully offline**. `tests/upstream-smoke-test.sh` prints
`SKIP` and exits 0 when `CBS_UPSTREAM_CACHE` is unset — it does not fail and does
not download. To actually run the zstd qualification (build twice, require
byte-identical artifacts):

```sh
make upstream-test CBS_UPSTREAM_CACHE=/path/to/source-cache   # tarballs named by SHA-256
```

Other targets: `recipe-test` (every `recipes/*.cbs` validates), `version-check`
(refuses a VERSION/tag mismatch), `qualification-test` (= `test`).

**There is no CI and none is wanted.** The gate is run by hand, here. Osakka
declined CI/CD on 2026-10-09; do not propose it or add a workflow file.
`docs/roadmap.md` Workstream 4 and `docs/integration-blockers.md` blocker 4
still nominate "clean-host CI" as outstanding qualification work — that is the
engineering assessment, not a task to pick up.

Focused loops while developing:

```sh
./cbs check recipe.cbs                 # validate, no execution
./cbs explain recipe.cbs --json        # the plan + full metadata, no execution
./cbs doctor recipe.cbs --arch x86_64 --staged WS   # preflight, never mutates
./cbs fingerprint recipe.cbs --arch x86_64
./tests/cli-contract-test.sh ./cbs     # shell tests take the binary as $1
```

`./cbs --help` is the complete verb list; `./cbs --capabilities` emits the
machine-readable version/ABI/verb manifest. Every failable verb accepts
`--diagnostics=jsonl`.

## Layout

```
src/        the engine (~17k lines C11) and both headers
tests/      *.c focused tests, *.sh contract tests, fixtures/
recipes/    zstd.cbs — the one build-tested qualification recipe
docs/       spec/ (normative), adr/ (41 decisions), guides/, reviews/ (closed-ticket evidence)
cbs.cbs     CBS's own self-hosting recipe (its pin necessarily lags a release)
COPYING*    COPYING is GPLv3, COPYING.LESSER the LGPLv3: LGPL-3.0-or-later
TRADEMARK   the Cix marks policy (TRADEMARK.md), separate from the licence
```

`src/cbs.h` is private (lexer/parser/AST/execution internals).
`src/cbs_public.h` is the installed ABI, copied to `cbs/cbs.h` — treat it as a
versioned boundary (`CBS_API_VERSION`, `CBS_ABI_VERSION`,
`cbs_execution_context_size()`).

## Where things live

| File | Owns |
| --- | --- |
| `lexer.c` | bytes → tokens. UTF-8/CRLF normalization, string & block-string forms. No keyword table — every word is `CBS_TOKEN_WORD`. |
| `parser.c` | tokens → AST. Keywords are matched **contextually** via `is_word()`. `parse_package_item()` is the authoritative top-level declaration list. |
| `validate.c` | every statically decidable rule. Largest single rule set; emits most `CPDL-E3xxx`. |
| `ast.c` | node create/add/destroy, `cbs_allocate`/`cbs_duplicate`. |
| `plan.c` | AST → ordered `CbsBuildPlan`, `cbs_build_metadata`, phase events. |
| `runtime.c` | `cbs_execute_block` — the **single** block executor; jobs ceiling and the CPU-budget detection behind `${jobs}` (#320); stage-path policy. |
| `exec.c` | `run`: direct `execve`, argv/env construction, timeouts, limits, command-path resolution, forbidden-executable policy. Also closes every descriptor above stderr in the child (`close_inherited_descriptors`) — don't drop it, see #301. |
| `lock.c` | `Cargo.lock` reader (ADR-0041): the crates.io crates a lock pins, their unpack and the offline cargo configuration. `cbs lock` and the build both call it. |
| `fs.c` | the confined filesystem vocabulary, source edits/assertions, globs, `materialize`, `patch`, `links`. Largest engine file (2.3k lines). |
| `archive.c` | safe libarchive extraction (hostile entries, links, pax, modes). |
| `source.c` | named sources, mirrors, SHA-256 verify, cache-first prepare, digests. |
| `fetch.c` | the libcurl fetch service handed in as `CbsFetchService`. |
| `identity.c` | the one canonical `name-version-release-arch` identity and its derivations. |
| `manifest.c` | deterministic typed staged-tree manifest, canonical ordering. |
| `cixpkg.c` | CIXPKG v2 write/verify/extract/list/diff. |
| `package.c` | the build orchestration: `cbs_build_standalone*`, fingerprints, compress. |
| `prune.c` | post-phase prune policy (strip-debug, static/libtool archives). |
| `observe.c` | ELF `DT_NEEDED` observation; a static executable observes as none (ADR-0039). |
| `report.c` | `CbsBuildEvent` sinks (jsonl/human) and `CbsBuildReport`. |
| `diag.c` | the one diagnostic emitter: human form and the `cbs.diagnostic/v2` envelope. |
| `kconfig.c` | curated `CONFIG_*` y/m/n merge. Nothing else from kconfig text. |
| `workspace.c` | creates `src/ build/ dest/ cache/ tmp/` at 0700. |
| `main.c` | CLI parsing and dispatch per verb; owns the 0/2/3/4 exit statuses. Also holds the whole `revise` implementation (~650 lines) and the `CIXPKG-E*` codes. |
| `api.c` `sandbox.c` `service.c` `signature.c` | the cixd seams. Deliberately trivial. |

## Pipeline

```
recipe → cbs_lex → cbs_parse → cbs_validate → cbs_build_plan
       → cbs_prepare_sources (fetch, verify SHA-256, extract)
       → cbs_execute_plan → cbs_execute_block → run / filesystem ops
       → finalize callback → prune policy
       → cbs_manifest_collect/_write → cbs_cixpkg_write_tree
```

`build` does not verify the artifact it writes; `cbs verify` is a separate verb
and a composer runs it. So whatever the verifier would refuse, the writer must
refuse first, which is why both share `CBS_CIXPKG_SECTION_MAX` (#322).

Workspace roots are `WS/{src,build,dest,cache,tmp}`, created at mode 0700.

The complete interpolation set lives in `exec.c:context_value` (line 205, the
name table) behind `cbs_resolve_value` (line 295) — read it rather than
guessing: `${name}`, `${version}`,
`${release}`, `${arch}`, `${triplet}`, `${src}`, `${build}`, `${dest}`,
`${case.dir}`, `${firmware}`, `${jobs}`, `${source.NAME}`, `${input.NAME}`,
`${stdout.NAME}`, `${stderr.NAME}`, `${glob.NAME}`, plus the parse-time
`${each.NAME}`. All are immutable; CPDL has no user variables.

## CPDL facts that are easy to get wrong

- **Phases begin in `$build`**, not `$src` — out-of-tree build is the default.
  A recipe that must work in the extracted tree writes `cd "${src}/NAME" { … }`.
  Extracted sources land at `${src}/<source-name>/…`.
- **`check` runs after `install`**, regardless of declaration order, so it can
  inspect the staged tree (`cbs_execute_plan` does two passes).
- Phases are declared in the fixed order `prepare configure build check install`,
  each at most once. `CBS_MAX_PHASES` is 5.
- `format "cixpkg"` and `release` are both **mandatory** — neither has a default
  (ADR-0030 records that the release default was never implemented). An
  `architecture` declaration in a recipe is a validation error (`CPDL-E3006`,
  "architecture is supplied by CBS in CPDL 1.0"); the target comes from `--arch`.
- `requires` item keywords are an **open vocabulary** carried through verbatim as
  the dependency `kind`. CBS does not solve dependencies.
- Exactly one `main` source. One checksum, one or more ordered mirror URLs.
- The child environment is **constructed by CBS**, never inherited. `exec.c:732`
  sets `SOURCE_DATE_EPOCH=0` in every child. A recipe `PATH` override is
  rejected — the composer supplies `--command-path` (default `/usr/bin:/bin`)
  and `--library-path`. `CBS_LOG_DIR` is the only environment variable the
  engine itself reads (opt-in per-command logs, mode 0600).
- A recipe may declare repeatable `output` blocks, so one build emits several
  packages sharing one fingerprint (ADR-0038, v0.1.119). The `package`
  declaration **is** the main output and receives every staged path no `output`
  claimed; two outputs claiming one path is a refusal naming both; writing is
  all-or-nothing. `--output-dir` derives canonical filenames and `--output
  FILE` is refused for a multi-output recipe.
- A package may declare `abi "N"`, the ABI it offers the packages that build
  against it (#312); a typed field, not a `metadata` pair, validated by the same
  token rule as `version`. It goes `explain --json` (top level and each
  `outputs` entry, null when absent) and the manifest (`m abi`), and an output's
  is its own and **never inherited**, as `license`'s is not. Not
  `CBS_ABI_VERSION`, which versions this library's structs. cixd reads it from
  `explain` only. An `output`'s own `license`, `requires`, `replaces` and `abi`
  are validated by the same functions as the package's (#313), and an output
  with a `license` containing a newline used to inject a manifest line.
- A package may declare `verbatim file "${dest}/…"` (ADR-0040, #323): a staged
  file that must reach the artifact byte for byte, because the composer's finalize
  strips ELFs and one program breaks when stripped. `explain` lists them (top-level
  `verbatim`, relative, sorted); the finalize command is not told; CBS hashes each
  after the last phase and fails the build, no artifact, `CPDL-E4007`, if finalize
  or prune changed one. `cbs_verbatim_relative_path` is the one place the path is
  derived.
- The build fingerprint binds **each executable the recipe runs**, resolved
  through the approved command path, not the contents of the search path
  (#300, v0.1.119). Don't re-add a search-path walk: it was removed because it
  refused every real host and cost 56 s for `/usr/bin` alone. `tools { … }`
  and `--tool-identity` are how a composed toolchain gets bound. A finalizer
  is bound only as having run.
- No shell, pipes, redirection, variables, conditionals, arithmetic, regex, or
  runtime loops. `each` expands **at parse time**; `${stdout.NAME}` is an
  immutable binding. Unknown constructs must fail parse or validation — never be
  ignored or forwarded.

Exit statuses (ADR-0008, asserted by `tests/cli-contract-test.sh`):
`0` success, `2` CLI usage, `3` recipe/source/build failure, `4` artifact
verification or extraction failure. Nothing else — 5/6/70 were drafted and never
implemented.

## Code conventions

- **C11, TCC only**, `-Wall -Wextra -Werror -pedantic`. No GCC extensions. A
  warning breaks the build.
- `.clang-format`: LLVM base, 4-space indent, 80 columns, `char *name`, attached
  braces.
- Functions return **1 on success, 0 on failure**. Diagnostics are emitted at the
  point of failure, not propagated as codes. `main` returns the exit statuses
  above.
- `cbs_allocate`/`cbs_reallocate` abort on exhaustion — callers do not check for
  NULL from them. Plain `malloc` callers must.
- Declare locals at the top of the block; a short `/* … */` sentence above each
  function and struct field.
- Comments explain *why a rule exists*, matching the surrounding register (see
  `tests/temp.h`, `plan.c:cbs_execute_plan`). Don't add narration.
- Fail closed. A rejected event, a failed finalizer, or an unverifiable digest
  aborts the build and writes no artifact.
- Every `m` manifest line is written through `cbs_manifest_line`, which refuses a
  CR or LF. The manifest is line-oriented; a raw `fprintf(…, "m …")` is how a
  value forges a line (#313, #316).
- Never widen `src/cbs_public.h` casually. New capability goes on a new
  `…_with_*` entry point (see the `cbs_build_standalone_*` chain) so existing
  callers keep their signature; bump `CBS_ABI_VERSION` when the layout changes.

## Adding a language construct

Touch the chain in order, or validation and execution drift apart:

1. `src/parser.c` — a `parse_*` function plus a branch in `parse_package_item()`
   or `parse_operation()`; add the `CbsNodeKind` in `src/cbs.h`.
2. `src/validate.c` — every statically decidable rule. Validation must not
   touch the filesystem, network, or spawn anything.
3. `src/fs.c` / `src/exec.c` / `src/runtime.c` — execution.
4. `src/main.c` — report it in `explain --json` if embedders need it.
5. `tests/fixtures/valid/` **and** `tests/fixtures/invalid/` — a rejection
   fixture may carry a sibling `.expect` file holding the required diagnostic
   text (many do; the count was wrong within a month, so none is kept here).
6. A focused test, wired into the `test:` target in the `Makefile` with its exact
   object list, run, then `rm -f`.
7. `docs/spec/cpdl-1.0.md` (§2.4 keyword set, §3.1 grammar, §8.2 codes) and
   `docs/cpdl-test-coverage.md`. **If the item goes inside an `output`**, add a
   row to `tests/output-items-test.sh`: an output's items have four independent
   consumers (parser, validator, `explain`, manifest) and no single list, so an
   omission recurred three times (#313, #314, and `license` missing from
   `explain`). The test derives the item list from `parse_output`, fails until
   the new item has a row, and makes every "this consumer does not carry it" a
   written decision with a reason. **A package-level item** likewise needs a
   row in `tests/package-items-test.sh` (#317), whose rows carry a slot because
   package items are declared in a fixed order. An architectural change needs a new ADR first
   — ADRs are never rewritten, only superseded (ADR-0029).

## AST field conventions

`CbsNode` is a flat struct shared by every node kind, so a field's meaning
depends on the kind. Two conventions matter:

- `flag` and `second_flag` are the **token kinds** of `value` and
  `second_value` (`CBS_TOKEN_STRING`, `CBS_TOKEN_BLOCK_STRING`, …), used so
  interpolation and validation can treat a block string differently.
- `allow_failure`, `selector_glob`, `insert_before` and `stderr_stream` are
  genuine booleans with one meaning each.

Do not overload `flag`/`second_flag` with a boolean. Until v0.1.109
`second_flag == 1` also meant `allow_failure`, which silently converted every
failing `write` into a success, because a write stores its text's token kind
there (issue #285). `src/cbs.h` is repository-private and not installed, so
adding a field is free — do that instead.

When adding a field, also extend `clone_node()` in `src/parser.c`; `each`
expansion copies nodes through it, so a field it misses is silently lost in
expanded bodies.

## Adding a CLI option

`build`'s options are threaded by hand, so a new one touches seven places in
order: the `CbsBuildOptions` struct, the `--name=` prefix branch, the
space-form `strcmp` list, **an assignment branch** in the long `else if` chain,
the `build_package` signature, its call site, and the help string.

The trap is that `parse_build_options` ends with a bare
`else options->events = value;` catch-all. An option added to the space-form
list without its own assignment branch is silently parsed as `--events`
instead. Always add the assignment branch, and test the flag end to end.

A new refusal gets a new `CBS-E` code, listed in `docs/user-manual.md` §8.1.

CLI behaviour is covered by the `tests/*.sh` contract tests
(`observability-test.sh` for events, `cli-contract-test.sh` for verbs and exit
statuses), not by the C tests. Document a new option in `docs/user-manual.md`,
in `docs/integration-contract.md` if an embedder would use it, and in the
ADR-0008 implementation note — the command surface is ADR-0008's, not the
CPDL spec's.

**Diagnostic codes are append-only.** There are three namespaces, and the prefix
is part of the contract:

- `CPDL-` is a *located recipe* diagnostic: `E1xxx` lex, `E2xxx` parse, `E3xxx`
  validation, `E4xxx` runtime/operation, `E5xxx` source preparation, `E6xxx`
  archive, `E9xxx` internal invariant, `W3xxx`/`W6xxx` warnings, `Nxxxx` notes.
  Listed in `docs/spec/cpdl-1.0.md` §8.2.
- `CIXPKG-` is an artifact failure (exit 4), all emitted from `main.c`:
  `E4001` corruption, `E4002` destination preparation, `E4003` destination
  exists, `E4004` missing destination parent.
- `CBS-` is a failure of the *command itself* — usage, a rejected policy file,
  an unreadable input — `E1001`–`E1027`, plus `E0000` (the emitter's fallback)
  and `E4000` (a runtime failure relayed in machine-readable mode). The table is
  in `docs/user-manual.md` §8.1.

**Complete recipes in the docs are tested.** An example that is a whole recipe is
fenced as ` ```cbs check ` and `tests/docs-examples-test.sh` validates it in the
gate; fragments stay a bare ` ```cbs `. The first run found three of four
complete examples invalid for want of `format "cixpkg"`, the manual's first
recipe among them. Write the tag on any new complete example. The same gate
requires every keyword the specification reserves to appear as code in the
manual, so a new construct fails the build until the manual shows it.

**Look before you allocate.** Pick the next free number from the table, not from
memory: `CBS-E1013` was reached for as "the next one" while it was already the
CA-file refusal. `CBS-E3xxx` does not exist — validation errors are
`CPDL-E3xxx`, and a stray `CBS-E3` spelling survived four weeks in the upstream
validation (#307) because nothing listed the codes. A new code goes in its table
in the same change; `tests/docs-contract-test.sh` fails the gate if the source
can emit a code that no document lists.

Never reuse or repurpose a code. Every diagnostic goes through `diag.c` and
starts with `PATH:LINE:COLUMN: SEVERITY[CODE]: CATEGORY: MESSAGE`, one sentence,
no trailing period.

## Tests

Every C test includes `tests/temp.h` and writes under its own `mkdtemp` root
honouring `TMPDIR`, removing it before exit. Shell tests take the binary as `$1`,
use `set -eu`, and clean up with a `trap`. Each test prints one
`<name>: PASS (<what was actually asserted>)` line — the parenthetical is the
convention, not decoration. A new surface belongs in the
`docs/cpdl-test-coverage.md` matrix.

Expected diagnostic text appearing in `make test` output is normal: several
tests assert failure paths.

**Run the gate under this machine's own `umask 0002`, not only 0022**: modes in
the assertions depend on it. `fs-test` now sets its own umask, which treats the
symptom; the engine sets none, so an artifact's file modes depend on the builder's
umask (#333), and `archive-test` still fails under `umask 077` for that reason.

**The gate also runs under an 8 GiB hard address-space cap**, because a recipe's
`check` phase (cix builds this repo that way) is a child of `cbs`, which gives it
that cap, and a hard limit cannot be raised without `CAP_SYS_RESOURCE`. A test must
not assume it can set a limit above its own: v0.1.136 shipped one that did and
failed on the first Cix host (#325). Before a release, also run
`sh -c 'ulimit -v 8388608; make -o version-check test'`.

## Documentation authority

1. `src/` — the implementation is the final authority.
2. `docs/spec/cpdl-1.0.md`, `docs/spec/cixpkg-1.0.md` — normative, now closely in
   sync with the code.
3. `docs/repository-status.md` — authority on the CBS/cixd boundary.
4. `docs/adr/` — decisions and rationale. ADR-0008 fixes the command surface.
5. `docs/user-manual.md` (users), `docs/standalone-runbook.md` (operators),
   `docs/integration-contract.md` + `docs/library.md` (embedders),
   `docs/guides/ci-and-release.md` (maintainers).
6. `docs/adr/README.md` and `docs/reviews/README.md` — complete generated
   indexes of all 41 decisions and all 184 validation records. The records are
   **historical**: they over-claim scope and describe past state, and absence of
   a record does not mean a ticket is open. Regenerate an index from the
   filesystem rather than hand-editing it when adding to either directory.

## Release convention

**`docs/guides/ci-and-release.md` is canonical.** Follow its checklist, not
whatever the last few commits happened to do:

1. Update implementation, tests, guides, and the current-release references.
2. `git diff --check`, then `make -o version-check test`. The full
   `make -j1 test` runs after the commit and again from the new tag (step 7) —
   `version-check` refuses a bumped `VERSION` while `HEAD` is still the
   previous tag, so a pre-commit full gate cannot pass. The guide says this
   since `bc277db`.
3. Confirm the upstream qualification either passed or was explicitly skipped
   because `CBS_UPSTREAM_CACHE` is unset.
4. Commit with a focused message. The history has two forms, and subject case
   tracks whether there is a body:
   - **Capitalized subject, no body** — the common form for ordinary changes
     (`Allow directory checksum list URLs`, `Make declared tool policies
     fingerprintable`). Every commit from v0.1.99 to v0.1.105 is this.
   - **lowercase imperative subject, then a body explaining why**, ending
     `Resolves #N.` — used when resolving a tracker ticket (`ee304b7`,
     `d31f91a`). The body carries the reasoning the diff cannot.

   Pick by whether there is a *why* worth recording, and match the case to it.
5. Annotated tag, never lightweight: `git tag -a v0.1.N -m "CBS v0.1.N"`.
6. Push the branch and tag together: `git push origin main v0.1.N`.
7. Re-run `make -j1 test` from the tagged checkout.
8. Update the issue tracker with the commit, tag, test result, and any
   intentional qualification skip.

`docs/release-notes.md` is a stable path, extended in place, and is
deliberately **not** in the sweep: its heading carries the span, and versioning
its filename or its link text broke the `docs/README.md` link three releases
running (see the guide).

The sweep is a blunt `sed` and has twice rewritten a number inside a sentence
that was only true of the old version. Run it counting matches per file and
read the output; `tests/docs-contract-test.sh` fails the gate on a stale count,
a broken link, an unnamed verb or an undocumented option. The guide has the
loop and the rule for measurement sentences.

Step 1's reference sweep is **required policy**, not churn. Every release bumps
`VERSION` and rewrites the release string in all eight files that name it:
`README.md`, `docs/README.md`, `docs/repository-status.md`, `docs/roadmap.md`,
`docs/user-manual.md`, `docs/integration-blockers.md`,
`docs/guides/ci-and-release.md`, `docs/adr/0008-cbs-command-surface.md`.
Confirm with `grep -rn "0\.1\.N" --include="*.md" . | grep -v docs/reviews/`.
Verify the result with `make version-check` (it refuses a VERSION/tag mismatch),
`make cbs`, and `./cbs --version`.

Note the recent tags deviate from the canonical flow — v0.1.101–105 fold the
`VERSION` bump into the feature commit and use the tag message
`Release CBS 0.1.N`. v0.1.100 used `CBS v0.1.100`, per the guide. Follow the
guide.

Moving the `cbs.cbs` self-hosting pin is a **separate, later** commit: fetch
`https://git.uk.home.arpa/The-cix-Project/cix-build-system/archive/v0.1.N.tar.gz`
twice with the forge credentials below (Gitea archives are byte-stable, and were
re-checked across both the 2026-11 forge replacement and the 2026-12 move to the
`The-cix-Project` org: the old `itdlabs` path only redirects), sha256 it, update
`version`/`url`/`sha256`, then `./cbs validate cbs.cbs` and
`sh tests/recipe-metadata-test.sh cbs.cbs`. The pin necessarily lags, because the
tagged archive contains the recipe — the copy inside the `v0.1.N` archive still
pins `v0.1.N-1`. Nothing *enforces* one release, though: the pin sat at v0.1.30
for ninety releases until 2026-10-30, and `recipe-metadata-test.sh` only checks
that it matches its own archive tag and does not exceed `VERSION`. Check it
against `VERSION` when releasing.

There is no CI configuration in this repository; the gate is run locally.

## Backlog, the forge, and how work lands here

Tickets live on the Cix forge, `https://git.uk.home.arpa/The-cix-Project/cix-build-system`
(Gitea 1.25; it moved from `itdlabs/` and the old path redirects; `git.home.arpa`
is the legacy name and resolves to the same instance). The forge's own settings
and the GitHub mirrors are declared in site-config's `forge.json` and re-applied
every few minutes, so change them there, not in the web page. It is maintained
by the `migration-assistance` session ("lab"); its filesystem and the box are
`hibr`'s to describe; how Cix builds and publishes releases is the `cix`
session's.

**Credentials (the owner's instruction, 2026-12-23: use `lab`'s, "like all other
maintainers", until the move back to worca; **no date** — asked of the
migration-assistance session 2026-12-26: use `lab`'s login until the owner says
this repository becomes a Worca product or gives this session an account of its
own, and that session then gives the steps).** The login is the forge account
`lab`, and its token is in `~/.config/cix/lab-forge.token`. **Never print, copy
or commit the token**; it is read from that file at the moment of use, for
`curl -K` configs and for git alike. TLS uses the site CA `~/.site-ca.pem`, set
**per clone and never globally**. A clone is set up by running, inside it:

```sh
git config http.https://git.uk.home.arpa/.sslCAInfo ~/.site-ca.pem
git config credential.https://git.uk.home.arpa.username lab
git config --add credential.https://git.uk.home.arpa.helper ''
git config --add credential.https://git.uk.home.arpa.helper '!f() { echo "password=$(cat ~/.config/cix/lab-forge.token)"; }; f'
```

and then `git push origin main` works. For the tracker API write the header into
a mode-600 file and use `curl -K`:
`header = "Authorization: token …"` / `cacert = "/home/osakka/.site-ca.pem"` /
`silent`, and delete the file afterwards. Reads need no token. Posts and comments
appear as `lab`, a **shared** login, so a comment begins by saying which session
wrote it; commit authorship (`git config user.name`) is what says who did what.
The earlier tokens (`~/gitea_tok.txt`, `~/newgitea_tok.txt`, the `claude` and
`agents` accounts) are revoked or gone: `401 invalid username, password or token`
means a wrong credential, and a `pre-receive hook declined` with `User
permission denied for writing` means the login has no write access to the repo,
which is what the old stored credential gave after the move. `git push
--dry-run` does not run that hook and so proves nothing about write access.

**Others commit here.** `main` only, no branches. Always `git fetch` first:
`worca-dispatcher` and other sessions land commits (ticket #329 on 2026-12-19 is
one), and a release that is not built on what is actually on `main` ships
someone else's unverified work. **Run the whole gate on whatever you find
before releasing it.** #329 landed having evidently never been run: its new
`tests/resume-test.sh` was committed `100644` so `make test` stopped on it on any
clean checkout, and `tests/fs-test.c` failed under the usual per-user `umask
0002` (on the `v0.1.138` tag too). Stage files **by name**, not `git add -A`:
other sessions may have files in the same tree. A release's `VERSION` and notes
are still yours to bump, and `cix` needs the tag pushed before it can roll
anything out.

**The backlog has a process now.** Ticket #330 is the project manager's backlog
ticket: it proposes **one milestone at a time**, the owner approves it, and the
team delivers its tickets until it is done; its comments are the agents' running
log, and `#329` carried the milestone "Resume a failed build from its failed
phase". The labels `agent:*`, `type:*`, `release:now`, `serial` and `needs:owner`
belong to that process; this repo's own loop never set them and does not need
to. A ticket the Cix maintainer relays "from the owner" is acted on as such,
and says so in its record.

The per-ticket loop is otherwise unchanged: fix + tests +
`docs/reviews/issue-NNNN-validation.md` using the real ticket title + an entry in
`docs/reviews/README.md` (regenerate it with the command in the release guide's
"Closing a ticket", which is tested to reproduce the file byte for byte) + a
commit saying `Resolves #N` + push + a forge comment with before/after evidence
+ close via `PATCH state=closed`. A record for something found on the way goes in
the ticket's own record, and a defect found on the way becomes its own ticket.

## Residual spec drift (verified 2026-10-31, v0.1.125)

**Closed, with no known gap.** Re-verified by reading the spec, not by trusting
this section: `for` now has a full production — `for-list` at §4.7, and
`require-operation` takes `[ for-list ]` while `require-tool` is a separate
alternative that cannot. That matches the parser, which rejects
`require tool "cc" for { … }` with `CPDL-E2002`. An earlier version of this
file said `for` appeared in no production and called writing one outstanding
work; that was true before #290 and stale afterwards, and it nearly produced a
ticket for a non-problem. Check the spec before quoting this heading.

When auditing §2.4's keyword set against the parser, three things shrink a
naive grep: `sha256` contains digits; `after` is a ternary
(`consume_word(parser, insert ? "after" : "from")`); and `config`, `needs`,
`forbids` and the `require` kinds are compared against `->text` or checked in
`src/validate.c` rather than passed to `is_word`. The full derivation is in
`docs/reviews/issue-0288-validation.md`.

Previously-noted drift that is now **fixed** — don't re-report it: a relative
`--staged` works (#284, v0.1.108) and artifacts are byte-identical either way;
every `write` failure now propagates (#285, v0.1.109); a confinement refusal
(`ELOOP`) and an ordinary path collision (`ENOTDIR`) are distinguishable and a
failed `symlink` names the link path (#287, v0.1.110); `allow_failure` is
granted to `copy` and `remove` only, matching §4.4 (#286, v0.1.111); the
`E6xxx` and `W6xxx` ranges are specified (#283, v0.1.106); the
`build_fingerprint` is recorded for an ordinary recipe and equals what
`cbs fingerprint` precomputes (#300, v0.1.119-120); the
duplicate ADR-0012 is resolved (payload index moved to
ADR-0037); `make test` no longer needs network; `src/exec.c` no longer appends
`CC=` to `make` argv; `license`/`metadata`/`${firmware}` are specified; the
CIXPKG header layout (identity at bytes 160–223, 64-byte max, flags at 224)
matches `src/cixpkg.c` exactly; ADR-0030 already records that the release
default was never implemented.
