# CBS v0.1.106 – v0.1.140, and the licence change

For Cix maintainers, recipe authors, and anyone embedding CBS. It covers the
licence decision of 2026-10-23 and the thirty-five releases of 2026-10-09 to
2026-12-26, which closed forty-seven tracker issues.

Read the thirteen **Act on this** items if you read nothing else. Items 3 to 13 are
the ones that change what cixd sees from a build it already runs today.

## Licence and marks

CBS is free software under the **GNU Lesser General Public License, version 3,
or at your option any later version** (`LGPL-3.0-or-later`). The owner's
decision of 2026-10-23.

- [`COPYING.LESSER`](../COPYING.LESSER) is the LGPLv3 and
  [`COPYING`](../COPYING) the GPLv3 it adds permissions to. Both texts are in
  the repository, verbatim, because the LGPL is defined as a set of additional
  permissions on top of the GPL rather than a standalone licence.
- The Cix name and marks are governed **separately**, by
  [`TRADEMARK.md`](../TRADEMARK.md), which also states what counts as an
  official Cix artifact. A licence grants no right to the marks.
- Neither a licence nor the marks policy grants infrastructure or support.

Nothing in the documentation is a licence term. Where a guide or a
specification and a licence text disagree, the licence text governs.

## Act on this

### 1. A `write` that fails now fails the build

Until v0.1.109, **every** `write` failure was reported as success. The build
exited 0, emitted no diagnostic, and produced a verified CIXPKG **silently
missing the file**.

The cause was an overloaded AST field: `second_flag` carries a value's token
kind, and the filesystem failure path read it as `allow_failure`. A quoted
string is a nonzero token kind, so every failing `write` looked permitted.

**What this means for you.** This does not break a correct recipe. It exposes
one that was already broken. A recipe whose `write` has been failing — a
read-only destination, a path collision, a full filesystem — built "green" and
shipped an incomplete package; it now fails loudly with `CPDL-E4004` naming the
path. If a build goes red on upgrade, the artifact it produced before was
wrong.

Worth re-checking any package whose contents have ever been unexpectedly
missing a file.

### 2. `allow_failure` on `move` is now rejected

CPDL 1.0 §4.4 grants `allow_failure` to `copy` and `remove` only. The parser
had been accepting it on `move` as well, and the flag was live at runtime. From
v0.1.111 it is a validation error:

```text
error[CPDL-E3004]: validation: move does not support allow_failure
```

The asymmetry is deliberate rather than an oversight. `copy` and `remove` are
best-effort over paths that may legitimately be absent; a `move` renames
something the recipe has just produced, so tolerating its failure hides a
defect.

**Measured before changing it, and re-measured on 2026-10-30:** across the
corpus, `move` appears 4 times and **none** of those uses `allow_failure`. This
breaks no recipe that exists.

### 3. Every build gets a fingerprint, and every cixd build had none

`cbs build` recorded `build_fingerprint unavailable` for **every recipe that
declares no `tools`** — which is every definition in the corpus, 2022 of
them as of 2026-10-31; none
declares one. Meanwhile `cbs fingerprint` printed a key for the same recipe and
architecture, so the integration contract's promise that the two agree was
false for every real recipe.

Separately, the pipeline wrote the literal string `"callback"` into the
finalizer material slot and then tried to open it as a path. It always failed,
so **every build that ran a finalizer recorded no fingerprint at all** — which
is every build cixd runs, since cixd always supplies one.

Both are fixed in v0.1.119 and v0.1.120.

**What this means for you.** A build you run today returns a key where it
returned `unavailable`, and that key equals what `cbs fingerprint` precomputes,
so it is usable for a cache lookup before building. Keys also *change value*
for the few recipes that had one, because the removed material (below)
contributed to them. No published key is affected: `cbs_version` is part of the
material, so every key already changed on every release.

**What the key binds, precisely.** The normalized recipe digest, the policy
versions, the architecture, the approved command and library paths, the
declared input digests, and **a digest of every executable the recipe runs**,
each resolved through the approved command path. It does not hash the rest of
the search path.

The reason it did not work is worth stating, because it changes what the key
means. CBS walked the whole command and library path as material, using the
*staged-tree* collector — so it applied CIXPKG packaging rules to `/usr/bin`,
where a setuid binary, a hard link, or a symlink pointing out of the directory
is perfectly normal. One such entry refused the walk and cost the build its
entire fingerprint, with a generic reason that named nothing. On the host this
was measured, `/usr/bin` and `/bin` hold 389 symlinks, 18 setuid binaries and
11 hard-linked files, and `/lib` is itself a symlink to `usr/lib`.

The walk had never run against a real host; its only test drove small synthetic
directories. Making it succeed was tried and measured: **56 s per build** for
`/usr/bin` alone, ~4 GB and 21,900 files across the default paths. So it is
removed rather than repaired, because CBS already binds each command the recipe
invokes by digest, and `tools { … }` and `--tool-identity` bind a composed
toolchain deliberately. A second toolchain-binding mechanism beside one that
works is the kind of parallel this project does not keep.

**If you need the whole toolchain bound, pass `--tool-identity`** — that is what
the option is for, and the same complete set must go to `fingerprint` and
`build`. Two caveats stated plainly: `fingerprint` accepts no
`--prune-policy`, `--firmware-root` or `--finalize-command`, and all three
enter the key, so a build using one is not predictable from the verb; and a
finalizer is bound only as *having run*, not by its own digest, so two
different `--finalize-command` scripts produce the same key.

### 4. A finalizer is now bound by what it is, so your keys change

Until v0.1.123 the fingerprint bound a finalizer only as *having run*: the
pipeline recorded a marker, so **two different `--finalize-command` scripts
produced the same key**. A composer that changed its finalizer got a cache hit
on an artifact the previous one built.

The deciding fact came from cixd's own source: it passes
`--finalize-command /build/finalize.sh` on every build, the path never changes,
and the content changes release to release. So CBS now digests the command it
resolved, and the key moves with content rather than with where the finalizer
sits. The digest is recorded in the artifact as `finalizer`, so a stored
artifact says what finalized it.

`cbs fingerprint` accepts `--finalize-command` too, resolved and digested the
same way, so a finalizer build's key is predictable before the build — which is
what the key is for.

From v0.1.124 the verb also takes `--prune-policy` and `--firmware-root`, the
last two inputs that entered the key and could not be given to it (#305). The
prune policy is **loaded** rather than named, because the key binds the three
rules it resolves to and not the file. So every input in the key can be given
to the verb, and the documentation no longer carries a list of exceptions to
the parity claim.

**For a library embedder:** pass the identity to
`cbs_build_standalone_with_finalizer()` or
`cbs_build_standalone_outputs_with_finalizer()`. An absolute path is digested;
any other string is bound verbatim, which is how an in-process callback
declares itself. A callback with **no** identity now gets no key at all —
`build_fingerprint unavailable`, reason `finalizer-unidentified` — because
binding a marker would leave a material input out of a key that looks
complete. A `--finalize-command` caller is always identifiable and so is
unaffected.

### 5. `CBS_ABI_VERSION` went 3 → 6; rebuild

Three releases changed the installed header. An embedder built against ABI 3
must be rebuilt, and the guard in `docs/library.md` is what catches it.

| Bump | Release | What changed in the installed header |
| --- | --- | --- |
| 3 → 4 | v0.1.117 | `CbsExecutionContext` gained the build-wide event counter |
| 4 → 5 | v0.1.118 | `CbsBuildEvent` gained `exit_status` and `signal` |
| 5 → 6 | v0.1.119 | `CbsBuildReport` gained `output_count` |

Upgrade the header, static archive and executable together from one tag, then
rerun the install contract test.

### 6. A recipe command no longer inherits CBS's descriptors

Reported by the cix maintainer against v0.1.120, which is also how it was
caught: CBS's own `make test` failed when CBS was built by CBS.

CBS builds the child's argv and environment from scratch and rejects a recipe
`PATH` override, and this note has always said the child environment is
constructed and never inherited. The **descriptor table** did not follow that
rule. A recipe command received, all open and writable:

```text
3 -> pipe:[…]                 the same pipe as CBS's stdout
4 -> /build/cbs-events.jsonl  the --events-file the composer passed
5 -> /tmp/#2 (deleted)        the same file as CBS's stderr
6 -> pipe:[…]
```

With `--events-fd N` the child inherited the composer's own event channel at
the number the composer chose.

**Scope, stated precisely.** The descriptor was present and writable, so a
recipe command could open `/proc/self/fd/4`. An attempt to forge or corrupt an
event through it did **not** succeed — CBS writes the stream through its own
`FILE*` and that offset overwrites what a child appends, and shells are a
forbidden executable, so `>&4` is not reachable from a recipe. Treat it as a
contract violation and a hardening gap, not a demonstrated forgery.

It also had a practical consequence beyond hygiene: a nested `cbs` inherited
whatever the outer one held, so no descriptor number could be assumed free.
That is what broke the self-hosted `make test` — an assertion that
`--events-fd 9` must be refused is only true where fd 9 is actually closed.

From v0.1.121 the child's table is constructed like its argv: after the `dup2`
calls and before `execve`, every descriptor above stderr is closed, enumerated
from `/proc/self/fd` (a soft `RLIMIT_NOFILE` of 2^20 is ordinary, and a million
`close()` calls per command is not). `tests/descriptor-hygiene-test.sh` is new
and in the gate.

From v0.1.123 standard input is constructed too: a recipe command gets
`/dev/null`. The reason is measured, not tidiness — in a cixd build container
the inherited fd 0 is `/dev/console`, so a command that reads standard input
**blocks** until the daemon's stall watchdog kills the build, giving a timeout
that points away from its cause. `/dev/null` makes it an immediate EOF and a
diagnosable failure. Redirected rather than closed, because a closed descriptor
0 is taken by the child's first `open()`. No corpus recipe reads standard
input.

The same self-hosted build then found the other direction, fixed in v0.1.122:
CBS validated `--events-fd N` against **its own** descriptor table rather than
the caller's. The stderr reporter's `dup` ran first and took the lowest free
number, so where the parent left 3..8 occupied it took 9 — and `--events-fd 9`
was checked against CBS's own dup of stderr, passed, and the event stream was
written there. Measured: refused with 3..7 occupied, accepted with 3..8.

A composer passing a stale descriptor number that collided with one of CBS's
own therefore had its events written into that descriptor instead of being
refused. The check now runs before CBS opens anything, which is what the
comment above it always claimed.

### 7. `${jobs}` is no longer always 1, so 28 recipes go parallel

The build bound `${jobs}` to 1 and nothing ever changed it, so every recipe that
passes `"-j${jobs}"` to a tool built single-threaded on every host, however many
CPUs it had. A kernel build on an 8-core host ran `make -j1`. ADR-0001 had said
`$jobs` is policy CBS chooses; the function that computes it, from #17, had no
caller.

`${jobs}` is now the CPU the build may use: the cgroup v2 `cpu.max` quota of its
cgroup and of each ancestor, rounded up, smallest wins, and the CPU affinity
mask, whichever is smaller, and 1 if neither can be read. `cbs build --jobs N`
sets it exactly and is not capped by what CBS detects; `N` must be a positive
integer or the build is refused with `CBS-E1025`. `cbs doctor` prints the value
and which source decided it. It is policy and not an input: the build
fingerprint, the manifest and `explain` do not carry it, and a recipe built at
`--jobs 1`, at `--jobs 4` and by default has the same fingerprint, which equals
`cbs fingerprint`.

In the corpus, 28 definitions pass `${jobs}` to a tool (25 with `"-j${jobs}"`,
31 occurrences, and 3 with `"--parallel=${jobs}"`), and each goes
parallel for the first time on upgrade. They have only ever been built at `-j1`,
so one that is not safe in parallel will show it now; `--jobs 1` holds the old
behaviour. 813 more declare `jobs $jobs`, which is accounting and changes
nothing, and the shipped `recipes/zstd.cbs` is one of them, so the upstream
qualification is not made parallel. cix will pass `--jobs` explicitly from the
budget it already holds, because detection is one process's view: the
`800000 100000` it saw is shared by every build running at once, and a build
container may have no cgroup mount at all, in which case detection sees only the
affinity mask.

For embedders: the existing `cbs_build_standalone*` entry points keep their
signatures and now detect where they bound 1, and `cbs_build_standalone_with_jobs`
and `cbs_build_standalone_outputs_with_jobs` take the value (`0` detects, a
positive number is used exactly). Pass `1` to keep the old behaviour. No layout
changed, so `CBS_ABI_VERSION` did not. A per-command `jobs N` is still not
checked against `$jobs`; the specification said it must not exceed it and
nothing enforced that, so #321 removed the sentence: `jobs N` is accounting
only, a recipe opts in to parallelism by passing `${jobs}` to its tool, and the
number is the caller's (`--jobs`) or the detected budget. It was a documentation
change and needed no release.

### 8. A package over 1 GiB is refused when it is built, and a refused artifact says why

A package whose payload was 1,594,381,678 bytes passed every gate, was written
and finalized, and was then refused by `cbs verify` with
`CIXPKG-E4001: artifact verification failed` and no reason (#322). The verifier
has always refused a manifest or a payload over 1 GiB before compression; the
writer did not know, and the limit was written down nowhere.

**`build` never verifies what it writes**: `cbs verify` is a separate verb, which
is why the refusal came late and as exit 4. The limit is now one constant,
`CBS_CIXPKG_SECTION_MAX`, used by the writer and the verifier with the same
comparison, and it is in the artifact specification. The writer checks the sizes
the manifest declares as a running total, before it opens a file, so nothing is
assembled or compressed first. The consequence for a composer: a package over
the limit now fails `build` itself, with **exit 3 and `CPDL-E4007`** naming the
size and the limit, and writes no artifact (with several outputs, none). It used
to build, and fail later in `verify` with exit 4.

Every refusal of `verify` and `extract` now says why after the same
`CIXPKG-E4001` prefix, in fixed words and numbers: a size over the limit, a
digest that does not match, a manifest line that is not a valid entry (with its
line number). It never echoes anything the artifact contains. Measured: one byte
over the limit is refused by the writer, exactly 1 GiB is written and verifies,
and so the two sides agree at the boundary. `list` and `diff` still say
only that verification failed (#327); they go through a different function and were
not changed. `inspect` does not verify the artifact at all, and an earlier draft of
this note wrongly counted it among them. Whether 1 GiB is the right limit is a format decision and is the
owner's; it was not changed. The new entry points are
`cbs_cixpkg_verify_tree_error` and `cbs_cixpkg_write_tree_with_flags_error`, which
take a buffer for the reason; the existing ones keep their signatures and behave
as before.

### 9. A composer can raise or remove the address-space ceiling, which node builds need

Every recipe command ran under an 8192 MiB address-space ceiling that nothing
could change (#324). Address space is not memory: V8 and WebAssembly reserve far
more than they use. Measured here, on node 23: one WebAssembly memory reserves
about 10 GiB of address space whatever its declared maximum, so under the 8 GiB
ceiling not even one can exist, and with a 16 GiB ceiling exactly one does. A
yarn 4 install, which does its zip work in WebAssembly in the main process and in
its workers, died at under 1 GiB of real memory ("Committing semi space failed",
8.3 GiB of virtual size, 0.9 GiB resident) in a 2,611-package Grafana front-end
build, measured by cix on node 24.21. `NODE_OPTIONS=--disable-wasm-trap-handler`
drops the guard regions and was tried first, because it needs no change here, but
V8 still reserves WebAssembly code space and the build died sooner, so it does not
rescue it. A recipe also cannot raise the ceiling itself: a hard limit needs
`CAP_SYS_RESOURCE`, which a build does not have.

`build --limit-address-space-mb N` sets the ceiling to N MiB, higher or lower than
the default, and `0` sets no limit at all. `0` is not infinity: a command inherits
whatever CBS has, which is what cixd wants, since it bounds memory by cgroup (8
GiB by default, raised to a recipe's declared `resources { memory }` up to an
operator ceiling, 12 GiB for Grafana) and measured a peak of 0.9 GiB resident. If
CBS is itself capped, `0` leaves that cap in place, and a value above an inherited
hard cap fails the command with a status of 125 and no better explanation, which
is not improved here. The default is unchanged, so nothing changes for anyone who
does not pass the option, and it is not in the build fingerprint. A value that is
not a non-negative integer is `CBS-E1026`. For embedders, `limits.address_space_mb`
may now be `CBS_LIMIT_UNLIMITED`, and `cbs_build_standalone_with_limits` and
`cbs_build_standalone_outputs_with_limits` take it with `jobs`; no layout changed.
**Act on this:** cixd should pass `--limit-address-space-mb 0`; an older engine
refuses the option as unknown, so pass it only to a build engine at this release.

**Take v0.1.137, not v0.1.136, for this** (#325). v0.1.136's own test for the
option failed in the `check` phase of cix's recipe for CBS, on two Cix build
images, and nowhere in the gate that was run here. A `check` phase is a child of
`cbs`, which gives it the 8 GiB default as a hard limit, and a hard limit cannot be
raised without `CAP_SYS_RESOURCE`, so a test that asserts `--limit-address-space-mb
16384` works cannot pass there. The engine was right and the test was wrong: it
now reads its own hard limit and asserts the refusal instead of the raise, skips
below the 8 GiB default, and prints what the build printed when it fails. v0.1.137
changes no engine behaviour. The gate is now also run under `ulimit -v 8388608`, as
the release guide says, and passes that way. The same report named a `grep` warning
in `tests/docs-contract-test.sh` (an escaped dash in an extended regular
expression), which is fixed.

### 10. `verbatim file`: a staged file the finalize must not rewrite

cix's finalize strips every ELF a package stages, and Claude Code's native binary
is a runtime with its application embedded in its own ELF and found by fixed
offsets (#323). Measured by cix: the staged file was 371,429,904 bytes and printed
`2.1.326 (Claude Code)`; after finalize it was 371,372,712 bytes and printed
`1.4.4`, the bare runtime. It installs and runs, and reports the wrong version, and
no check on the file can tell it from one that is safe to strip.

A recipe now says so: `verbatim file "${dest}/usr/bin/claude"` at package level,
beside `privileged`, repeatable, one non-glob path each (ADR-0040). `cbs explain
--json` reports the declared paths at top level as `verbatim`, relative to the
staged root and sorted (`[]` when none). CBS hashes each declared file after the
last phase and again after the finalize and after its own prune, and fails the
build, writing no artifact, with `CPDL-E4007`, naming the path and the stage, if the
bytes changed or the file is gone. `strip-debug` and the archive rules skip declared
files. A declaration that names a missing path, a directory or a symlink is refused
the same way, and a glob, a path outside `${dest}`, `..` and an empty path are
`CPDL-E3004`.

**Act on this.** The finalize command is still run as `CMD STAGED_ROOT` and is
told nothing else, so cixd reads `verbatim` from `cbs explain` at publish and makes
its finalize skip those paths; if it does not, the build fails, which is the point,
because the failure being fixed was silent. **An engine that does not know the
keyword refuses a recipe that uses it**, so the engine that runs `explain` at
publish and the engine that runs `build` must both be on this release before any
recipe declares one. cix's order: this release, then it reaching every `cbs` install
(builder, control-plane root, floor), then a cix release whose cixd reads `verbatim`,
and only then the Claude Code recipe. The declaration is part of the recipe, so it
changes the build fingerprint, and the build and `cbs fingerprint` agree. Measured
cost: about 1.3 s per hash pass for a 371 MB file, against 22.7 s for the whole
build. No corpus definition uses the word. The artifact format, the manifest and
the installed header are unchanged. The design was agreed with cix, and the owner's
go-ahead reached me through the box's maintainer; he has not read the ADR text.

### 11. A failed build can be continued from its phase: `build --from-phase` (#329)

A build that fails in `install` after an hour could only be rerun from nothing:
a whole build extracts the main source again over the `${src}` the failed run
kept, and that is refused. `cbs build --from-phase PHASE` continues in the
workspace the failed run left (`--staged`). CBS still fetches and verifies every
source against the recipe's digest, extracts none, and runs no phase before
PHASE; `check` still runs after `install`. A whole build now writes a `progress`
file once its sources are extracted, the digest of each source and of each phase's
tokens, and a resume is refused with exit 3 and the reason when the workspace has
none, a source differs, or a phase before PHASE differs. The phases it runs start
over whatever the failed run left, so a phase that must tolerate that is the
recipe's to write. The library entry point is `cbs_build_standalone_from_phase`;
no layout changed, so `CBS_ABI_VERSION` did not. Like `--jobs` it is not in the
build fingerprint.

**Read this note as written by the person who released it, not who built it.** This
change was landed by the project's dispatcher on 2026-12-19 and I did not write or
review it. Before releasing it I ran the whole gate, and the gate had **evidently
not been run on it**: its QA had read the patch only, because the test box lacked
the `libarchive` and `libzstd` headers, and the commit could not have passed. Two things were wrong and are fixed in this
release, neither in the engine: `tests/resume-test.sh` had been committed without its
executable bit, so `make test` could not run it on any clean checkout, and
`tests/fs-test.c` (not new, and failing on the `v0.1.138` tag too on a host whose
`umask` is the usual `0002`) only passed under `0022`; it now sets its own. With
both fixed the gate passes uncapped and under `ulimit -v 8388608`, with
`resume-test` passing.

### 12. `upstream` takes `http-index` and a release `line` (#332)

cix is about to follow upstreams beyond kernel.org and Gitea (cix#828, cix ADR-0428)
and two things were missing from the `upstream` block. **The provider `http-index`**
is for a project whose releases are the files in a web directory (GNU mirrors,
OpenSSH, curl, PostgreSQL). It takes the existing `source` and `verify`, needs its
block (it has no defaults to stand on bare), and is only a name: CBS performs no
discovery. **`line "TEXT"`** is the release line a package stays on: `line "3.13"`
takes 3.13.18 and never 3.14.0. It is the word `any` or one to three dot-separated
numbers, once. When it is numbers the recipe's own `version` must be on it, equal
to it or starting with it followed by a character that is not a digit, with one
leading `v` ignored: `10.4p1` is on `10`, `3.130.1` is not on `3.13`; a version off
its line is `CPDL-E3004`. `cbs explain` reports it as `"line"` between `source` and
`verify` and **omits the key** when undeclared, so a consumer that predates it sees
the object it always saw. `cbs revise` keeps it, and refuses a revision to a version
off it (exit 3, nothing written) because it validates the revised recipe.

**Act on this.** cixd already reads both. An engine older than this release refuses a
recipe that uses either, so the engine that runs `explain` at publish and the engine
that runs `build` must both be on this release first. No corpus definition declares a
`line` or `http-index` yet (3420 definitions at `origin/main` `ab83ea62`, 609 with an
`upstream` block, all validating), so nothing changes until one does.

### 13. A recipe can name a project's own lockfile: `lock "cargo"` and `cbs lock` (#334)

A Rust recipe declares every crate of the project's `Cargo.lock`: four lines each
(url, checksum, unpack directory, `.cargo-checksum.json`), 654 crates and 5,359
lines for vaultwarden. The copy is wrong at the next release, so the package cannot
follow its upstream; `cbs revise` can change the main source and nothing derives the
rest. CBS is now the one reader of the lock (ADR-0041; Cix ADR-0430, stage 1,
accepted by the owner on 2026-12-23).

```cbs
lock "cargo" {
    source "vaultwarden"
    file "vaultwarden-${version}/Cargo.lock"
    into "${build}/vendor"
}
```

- **`cbs explain --json`** has a top-level `locks` array (`kind`, `source`, `file`,
  `into` relative to the workspace), `[]` when none, so cixd knows before any fetch
  that a second list follows. `explain` still reads no archive.
- **`cbs lock RECIPE --source NAME=ARCHIVE …`** reads the lock out of the verified
  archive, by content and not by its name, and prints `cbs.lock/v1`: per lock its
  entries, each with `name` (`NAME-VERSION`), `urls` (https only), `checksum` as
  `{kind, value}` (`sha256` only) and `place`, sorted by name. A refusal exits 3
  with the dependency first on stderr (`CBS-E1027`) and prints nothing.
- **The build runs the same reader.** Each crate is taken by checksum from `--cache`
  as a declared source is, so the build needs no network of its own; CBS unpacks it
  to `into/NAME-VERSION` (refusing a crate whose one top directory is not exactly
  that, or that writes outside it), writes its `.cargo-checksum.json`, and writes
  `INTO.config.toml`, a source replacement with `[net] offline = true`, which the
  recipe passes with `cargo build --locked --config`. The manifest has one
  `lock-source NAME URL sha256:VALUE` line per resolved crate.
- **Stage 1 is crates.io with a checksum.** Refused by name, dependency first: a
  `git+` source (with its url), another registry, a missing or malformed checksum, a
  name or version outside cargo's character set, one name and version pinned twice,
  a lock over 16 MiB or pinning more than 8192 crates. The project's own packages,
  which have no source, are skipped. Git dependencies are a later stage; an entry's
  `origin` is where they will come in.

Measured on the real vaultwarden 1.37.5 archive: 654 entries, every checksum one the
existing hand-copied recipe declares, in 0.05 s. A small project with one real crate
was built by `cargo build --locked --offline` against the tree CBS laid out.

**Act on this.** cixd reads `locks` and runs `cbs lock` itself (the Cix maintainer's
branch `adr-0430` is written against this shape); the engine that runs `explain` at
publish and the engine that runs `build` must both be on this release. Nothing
changes for a recipe that declares no `lock`.

## New capability: several packages from one recipe

A split package — `cixctl` carved out of `cix`, or a `-dev` set — used to need
a second recipe pinning the same source and running the same build. That is two
sources of truth for one build action: they can drift, and nothing in either
artifact said they came from the same compile.

From v0.1.119 a recipe may declare `output` blocks (ADR-0038):

```cbs
package "cix" {
    version "1.4.0"
    release 2
    format "cixpkg"
    requires { runtime { library "libarchive" } }

    output "cixctl" {
        files { "usr/bin/cixctl" }
        requires { runtime { library "libcurl" } }
        license "LGPL-3.0-or-later"
    }
    output "cix-tools" { files { glob "usr/bin/mk*" } }

    build { … }
}
```

```text
cbs build cix.cbs --arch x86_64 --staged WS --output-dir DIR
  -> cixctl-1.4.0-2-x86_64.cixpkg      usr/bin/cixctl
  -> cix-tools-1.4.0-2-x86_64.cixpkg   usr/bin/mkbootroot, mkinstalleriso
  -> cix-1.4.0-2-x86_64.cixpkg         usr/bin/cixd, and the directories
```

The rules that matter when you write one:

- The `package` declaration **is** an output — the main one — and receives
  every staged path no `output` claimed. So carving one binary out of a large
  package does not mean enumerating the rest.
- A path two outputs claim is **refused**, naming the path and both outputs,
  rather than resolved by declaration order. A package's contents must not
  depend on the order its outputs happen to appear in.
- Either every artifact is written or none is. A failure part way through
  unlinks what it wrote, so a repository never holds part of a set.
- `files` reuses the glob vocabulary `copy` and `require glob` already have.
  `files { glob "**" }` claims everything, including the directories, and the
  main package is then not emitted.
- An output may carry its own `requires`, `license` and `replaces`.

**CIXPKG v2 is unchanged.** Each output is an ordinary artifact that verifies
and extracts standalone, with its own identity and digest. All of them record
**the same `build_fingerprint`**, because there was one build action — that
shared value is what says these artifacts came from one build and cannot have
drifted from each other.

`cbs build --output-dir DIR` derives the canonical
`name-version-release-arch.cixpkg` per output. `--output FILE` is the
single-output form and is refused when a recipe declares more than one, since
one path cannot name several artifacts.

**The corpus was unaffected on arrival** — the grammar is additive, so every
recipe stayed valid without edits. It is now in use: as of 2026-10-31
`cix@0.2.57-639`, `-640` and `-641` declare `output "cixctl"`, splitting the
client out of the `cix` package, which is the cix#378 case ADR-0038 was written
for. One package uses it so far. All 2022 definitions validate.

Approval remains the repository's decision. CBS's part is that the fingerprint
is in every artifact's metadata and the digests are in `explain` and the
events, so an approval naming the build action can be checked against each
artifact.

## New capability: a package declares the ABI it offers

A package may now declare `abi "N"`, the ABI it offers to the packages that
build against it (#312, from cix ADR-0373). Only the provider knows when that
changes. On 2026-11-03 hibr moved its module ABI from 16 to 17, longwire's
installed build was still ABI 16, nothing rebuilt it, and a container
crash-looped on `abi 16, shell expects 17`. Software that composes builds can
now notice that from the provider's own declaration instead of from a crash.

```cbs
package "hibr" {
    version "0.99.432"
    release 1
    format "cixpkg"
    abi "17"
    ...
}
```

It is a typed field and not a `metadata` pair, so it is validated: a non-empty
token with no whitespace and no `/`, the rule `version` follows, at most one per
package. It is reported in `cbs explain --json` as a top-level `"abi"` and on
each `outputs` entry, null when absent, and recorded in the artifact manifest as
`metadata abi`, so an installed provider says what it offers.

An `output` may declare its own. **An output's is never inherited**: one that
declares none reports null even when the package declares 17, so a consumer
reading the exact entry it composed never gets another entry's value. cixd reads
it from `explain` only, because a hold has to be decided before the provider's
artifact is fetched, and confirmed per-output was the shape it wanted.

CBS validates and reports; there is no constraint language and no comparison,
and deciding what a change means is the orchestrator's. **It is not
`CBS_ABI_VERSION`**, which versions this library's own structures and is
unchanged at 6: the installed header is untouched, and a process-boundary
consumer is unaffected either way. No new diagnostic code was needed.
## Unblocked

### edk2, OVMF and qemu are extractable

One escaping symlink used to refuse an entire source archive. edk2 carries
exactly one — `EmulatorPkg/Unix/Host/X11IncludeHack` → `/opt/X11/include`, a
dangling macOS path in a subtree no consumer compiles — and qemu vendors the
same file under `roms/`. Both packages were unbuildable, and the refusal
aborted mid-extraction, leaving a partial `$src`.

From v0.1.106, a symbolic-link member whose target leaves the extraction root is
**skipped and named**, not fatal:

```text
warning[CPDL-W6001]: source: source `edk2`: member
  "edk2-master/EmulatorPkg/Unix/Host/X11IncludeHack": skipped: symbolic link
  target `/opt/X11/include` leaves the archive root
```

The confinement rule is unchanged. Never creating the link satisfies "nothing
is written outside the root" exactly, so refusing the archive protected nothing
further while denying every legitimate member. A link named explicitly in an
`extract { member … }` block is still a refusal, and an escaping *hard* link
still fails, because that would expose outside content rather than dangle.

This was reported against cix#584. As of 2026-10-30 the corpus carries
`ovmf`, `qemu`, `edk2-basetools`, `nasm` and `acpica`, and they validate —
`ovmf` fetches the edk2 tarball directly and `qemu` the qemu tarball that
vendors it.

### A relative `--staged` works

The build roots were composed straight from `--staged`, so a relative value
produced relative roots, and confinement refuses a root that is not absolute.
Every confined operation then failed with the message for an *attempted escape*,
naming a path that was inside the roots and present on disk:

```text
error[CPDL-E4005]: runtime: required file `${src}/…` resolves outside the
  confined build roots
```

From v0.1.108 the workspace is resolved once, before any phase runs, for the
library entry points as well as the CLI. Workspace spelling cannot reach the
artifact: the gate builds the same recipe through a relative and an absolute
workspace and requires byte-identical output.

### A plain-text source is no longer a malformed archive

`materialize` exists for configuration fragments, and a whole class of them was
refused. libarchive's mtree reader claims any text whose first line reads
`word key=value` — `contents`, `mode`, `size`, `uid`, `gid` are all mtree
keywords — and CBS escalated that guess to a hard `CPDL-E6001`. **JSON could not
be materialized at all.**

Fixed in v0.1.114. A format CBS cannot parse, in a format it does not support,
is an ordinary file; one it *can* parse but does not support stays a deliberate
refusal, so a real cpio is not materialized as an opaque blob.

Latent rather than live: no corpus source was a text config at the time.

### `links` accepts a statically linked executable (v0.1.132, #319)

`links` refused any ELF with no dynamic section, so `forbids "libc.so.6"` on a
static executable failed with `CPDL-E4004` while the same assertion on a
static-pie, which has a dynamic section and no `DT_NEEDED`, already passed. The
answer depended on how the linker laid the file out and not on what it linked,
and a recipe that builds a static binary had no way to assert anything about it.

A file with no dynamic section is now observed as having no dependencies when
its headers say completely that it is static: type `ET_EXEC`, at least one
loadable segment and no interpreter. `forbids` passes on it and `needs` fails
with `CPDL-E4005`, naming the library. A file that only looks static is still
refused: one that names an interpreter but has no dynamic section (a dynamic
executable that lost it), a shared or relocatable object without one, an
executable with nothing loadable, and a header table that runs past the end of
the file. The rule and its rejected alternatives are ADR-0039.

This only turns failures into passes; no build that succeeds today can fail. The
one visible difference is the diagnostic for `needs` on such a file, which is
`CPDL-E4005` where it was `CPDL-E4004`; the exit status is 3 either way. None of
the 14 corpus definitions that use `links` is affected (the one with `forbids`,
`btop@1.4.7-3`, is a dynamic executable). `forbids` is a statement about
`DT_NEEDED`, so a static binary that carries its own libc passes `forbids
"libc.so.6"`, and a recipe cannot assert the absence of libc code with `links`.

**For embedders:** `cbs_observe_dependencies` is in the installed header, and
for a static executable it now returns 1 with no callback where it returned 0.
`CBS_API_VERSION` and `CBS_ABI_VERSION` are unchanged because no signature or
layout changed, so the difference is in behaviour only; a caller that treated 0
as "skip this file" will now see 1 and zero observations. `docs/library.md`
states it.

## For cixd and other embedders

### The event stream can leave standard error

`cbs build --events human|jsonl` has always written to standard error, so a
parent that wanted an operator-readable log gave up the structured stream, and
one that wanted records put them on the same descriptor as every child's output.

From v0.1.107 two options name an independent destination:

```sh
cbs build RECIPE.cbs --arch ARCH --staged WS --output ART \
    --events human --events-fd 3     # prose on stderr, JSONL on fd 3
```

`--events-file FILE` is the same thing to a path. The destination always
carries JSONL, needs no `--events` of its own, and pairing it with
`--events jsonl` moves the stream rather than duplicating it. CBS duplicates the
descriptor, so closing its reporter never closes one the parent still owns, and
a descriptor that is closed or not open for writing is a usage refusal — exit 2,
`CBS-E1022` — *before* the build begins. `--report` aggregates the same events
either way.

This also settles a stale note in cix ADR-0275, which says CBS emits no phase
event and cites issue #131 as outstanding. `phase-begin` has in fact been
dispatched for some time; only the destination was missing.

### Event sequence numbers are now monotonic — cix#388 can stop ignoring them

`cbs_emit_build_event` advanced the counter held in whichever context it was
handed, and a phase, a `cd` block and a `check` case each execute in a copy.
The copy's counter advanced for events nobody else saw and was never carried
back, so a `phase-end` carried a number lower than the commands inside its own
phase, and the next phase reissued numbers already used.

Measured on a three-phase, four-command fixture: **17 events, 9 distinct
sequence numbers**, with 3 through 8 each issued twice. The integration
contract's claim that they increase monotonically within a build was simply
false, which is why cix#388 ignores the field.

From v0.1.117 the counter belongs to the build: `CbsExecutionContext` carries a
pointer to the originating context's counter, the pipeline sets it once, and
every copy inherits the pointer rather than a value. Carrying it back from each
copy was rejected — there are three copy sites today and a missed write-back
reintroduces the defect silently. A shared pointer is correct by construction.

`sequence` is now dependable as an ordering key and a gap detector.

### `command-end` carries the command's own exit code or signal — cix#489

`status` is whether the command met its recipe's expectation, so a command
killed by a signal and one that exited 2 both reported `1` and nothing else.
"Which command failed, and how" is the first question asked of a build report,
and both values were already in hand at the wait site and dropped.

From v0.1.118 `CbsBuildEvent` carries:

- `exit_status` — the command's own code, or `-1` when it did not exit;
- `signal` — what killed it, or `0`.

The human reporter now says `FAILED (exit 1)` and `FAILED (signal 15)` rather
than a bare `FAILED`. A timeout therefore reports the signal that enforced it
instead of looking like an ordinary non-zero exit.

### The build report counts outputs

`CbsBuildReport` gains `output_count`. When it exceeds 1, `artifact` and
`artifact_digest` are left **empty** rather than naming one of N as though it
were all of them; `artifact_bytes` and the other totals accumulate, because a
total is one fact about the build. The `artifact-finalized` events enumerate
the artifacts, one per output.

`cbs explain --json` reports an `outputs` array **always**, main package first,
even for a single-output recipe — one shape to read rather than two. Each entry
carries the output's name, its `files` selectors and its own `requires`, in the
same serialization the top-level `requires` uses. An orchestrator therefore
knows what a recipe provides before building it.

### `check` and `validate` are the same command

Exact synonyms, both accepting `--json`. `--help` previously presented one as an
alias of the other and advertised `--json` on only one; the README said the
alias ran the other way. Each verb reports itself in the `cbs.diagnostic/v2`
envelope, which is their only observable difference.

## Diagnostics

Each of these was a correct refusal carrying a message that described something
else. The project's rule is that a failure names what failed.

| Was | Now | Release |
| --- | --- | --- |
| a non-directory parent reported `ELOOP`, indistinguishable from a confinement refusal | `ENOTDIR` for a collision, `ELOOP` kept for a symlinked parent | v0.1.110 |
| a failed `symlink` named its target | names the link path it could not create | v0.1.110 |
| `require tool … for` gave a generic "expected phase operation" | `CPDL-E2002` naming the rule | v0.1.112 |
| a `materialize` destination refusal named the source, and said the source was at fault | names the destination, with its own reason | v0.1.116 |

The first row matters most: a genuine escaping-symlink refusal and an ordinary
path collision produced the identical string, so an operator could not tell a
security refusal from a typo.

New codes, both appended rather than reused: `CPDL-W6001` (archive member
skipped) and `CPDL-E2002` (unexpected token, which §8.2 had allocated and
nothing emitted). The `E6xxx` and `W6xxx` ranges are now specified.

**A validation error was emitted under the wrong prefix (v0.1.126, #307).**
Thirteen errors in the `upstream` validation were emitted as `CBS-E3002`,
`CBS-E3004` and `CBS-E3006` — a validation code in the namespace reserved for
the command's own diagnostics, defined in no document — instead of the
documented `CPDL-E3002`, `-E3004` and `-E3006`. They arrived in one commit on
2026-10-02 and went unnoticed for four weeks because nothing listed the codes.
They are now `CPDL-E3xxx`. This is a normalisation, not a repurposing: each site
already matched the documented meaning of the number it carried. If you matched
the `CBS-E3` spelling literally, match `CPDL-E3` instead; cixd was asked and
matches neither prefix.

**A `privileged` declaration that matched nothing was accepted (v0.1.133,
#318).** The specification says the declared path must resolve to one file and
the staged entry must match it exactly, but only the converse was enforced: a
setuid entry with no declaration was refused, while a declaration for a path that
did not exist, or staged at a different mode, built silently. It now fails the
build with `CPDL-E4007`, naming which of three it is (no such path, not a regular
file, a different mode), and writes no artifact. It was held for a release
because it turns builds that succeed today into failures, and cix was asked. The
corpus has six declarations; five have published artifacts whose manifests show
the declared path and mode, and the sixth (`probe-privmkdir@2`) was built with
the new engine from its real source and stages 4711. None changes. A rebuild of
openssh and linux-pam was not run, since it needs their full dependencies; their
published manifests are what those builds staged.

**A manifest line could be forged through a recipe path, a source URL, a tool
alias and a staged directory name (v0.1.131, #316).** The manifest is
line-oriented, so a value holding a line break ends its own line and begins
another, in an artifact that still verifies; #313 had closed the one reachable
through an output's `license` and left the writer itself as a larger decision.
Four more were open and each was reproduced: the recipe path given to `cbs
build` (a composer value, so no recipe rule could see it), a source URL, a
`tools` alias, and the name of a staged directory, which wrote `metadata forged
yes` into an artifact that still listed. A staged file name with a line break
wrote an artifact that then failed verification. A first reading of this fix
called the staged names "already refused"; the probe behind that had forged a
file that did not exist, and a review caught it.

Every `m` line is now written by one function, `cbs_manifest_line`, which
refuses a CR or LF in the line it formats, and every entry is refused at the
point it is made if its path holds one. A build whose recorded values or staged
paths contain one fails, with `CPDL-E4001` or `CPDL-E4007`, and writes no
artifact. The two recipe values are also refused at validation with a located
`CPDL-E3004`, and a source URL or alias with whitespace was never legitimate.
The corpus recipes are unaffected: all 2515 definitions at `origin/main` still
validate. What was not measured is whether any real build stages a path with a
line break, because only the recipes were validated and none was built. This
adds no capability; it is the floor under the manifest.

**`explain` dropped an output's own `replaces` (v0.1.130, #314).** Each
`outputs[]` entry now carries a `"replaces"` array, empty when it declares none,
so an orchestrator reads a takeover declared on an output from that output's own
entry. The main entry reports the package's and an output its own, never
inherited, the rule `license` and `abi` already follow. cix measured the
consequence: a `replaces` on an output was accepted by `explain` and reported
nothing, so the install that needed it was refused by cix's one-owner rule, and
moving `libgcc_s.so.1` into a `gcc-libs` output (cix#680) depends on it. No
artifact records `replaces` at any level, so this is `explain`-only. The one
serializer now serves the package and every output.

**An output's own `license`, `requires` and `replaces` were never validated
(v0.1.129, #313).** The validator checked an output's name and `files` and
nothing else, so an empty license, a `requires` naming an empty library, and a
second `license` were all accepted where the package-level equivalent is
rejected. The one that mattered was a `license` containing a newline: the
manifest is line-oriented, so `license "MIT\nm injected value"` inside an output
wrote `metadata injected value` into an artifact that still verified, letting a
recipe author forge any key in that output's manifest, `build_fingerprint`
included. Outputs now get the package's rules, from the same functions, with at
most one of each item, reported as `CPDL-E3001`, `E3002` or `E3004`. No corpus
definition was affected. The manifest writer itself still writes whatever it is
handed; that is recorded in the issue as a larger decision, not fixed here
(closed in v0.1.131, #316).

**`links` on a file that is not an ELF object printed an unrelated cause
(v0.1.128, #310).** The assertion correctly failed, but its diagnostic said
`errno=17 (File exists)` for a shell script, and `errno=2 (No such file or
directory)` on another run, because the observer returned without setting
`errno` and the caller printed whatever an earlier call had left. It now reads
`errno=8 (Exec format error)`. The same assertion had no test for any of its
failure paths, only one positive case; a missing needed library, a present
forbidden one, an absent forbidden one and a non-ELF file are now covered.

**The command's diagnostic codes are now written down.** Twenty-two of the
twenty-four `CBS-E1xxx` codes appeared in no document, so "codes are
append-only" referred to a registry nobody could read. They are a table in the
user manual (section 8.1), together with `CBS-E0000` (the emitter's fallback)
and `CBS-E4000` (a runtime failure relayed under `--diagnostics=jsonl`), and the
documentation gate now fails if the source can emit a code that no document
lists.

## Specification corrections

No behaviour change; the specification was describing less than the
implementation accepts.

- §2.4 claimed to list the complete keyword set and listed 70 of **109**,
  missing 39 including the phase name `install`. Since the sentence after it is
  normative — an unknown word is an identifier only where the grammar permits
  one — that list defines what is reserved, and it left `install`, `license`,
  `metadata`, `replaces`, `resources`, `tools` and `privileged` looking
  available for a recipe author's own use.
- §4.7's `require-operation` omitted both `for` lists and `require config`
  entirely, and its prose claimed `for` works on any require operation when
  `require tool … for` is a parse error.
- The CIXPKG v2 specification never mentioned the `m key value` manifest
  metadata line that CBS writes, while instructing readers to treat an unknown
  line type as corruption — so a second implementation built from it would have
  rejected CBS's own artifacts.

## Verification

`make -j1 test` is the gate: 60 test groups, run by hand, offline. Every release
above passed it before the commit, after the commit, and again from the tagged
checkout. The parser and validation suite is 104 cases, and they also pass under
TCC bounds instrumentation (`tcc -b`), re-run at v0.1.140, together with
`tests/lock-test.sh` and `tests/package-items-test.sh`.

The broader check is the recipe corpus, which is not in this repository:
**3652 CPDL definitions across 320 distinct packages, all validating** against
v0.1.140 at `origin/main` `9936831c` on 2026-12-26, up from 1010 and 181 on
2026-10-09 with no shell recipes remaining. None declares a `lock`. 609 of them
declared an `upstream` block when last counted at v0.1.139, none yet a `line`. The figure moved six times in one
day on 2026-10-31 and has not stopped, which is why no living document carries
it and it is quoted only here, in a dated record. Two of the facts the design
leans on were re-counted at v0.1.131 and are unchanged at v0.1.132: still no definition declares `tools`, and
`output` is now in 85 definitions, up from 80. The rest were last measured at
v0.1.130 on 2026-11-16 and not re-measured here: those 80 were in 17 packages,
`cix` the most, real recipes put `requires` in an output in about 70 definitions
and `replaces` in 3, none put `license` or `abi` there, and all 80 were run
through `explain`, each reporting `replaces` on every entry.

The real-package qualification — build zstd twice, require byte-identical
artifacts — is the one gate step that does not run by default; it needs
`CBS_UPSTREAM_CACHE` pointing at a digest-keyed source cache.

## A note on trusting this document

From v0.1.125 the claims in CBS's documentation that *can* be checked are
checked by the gate: that every file the release guide names contains the
release string, that the ADR, validation-record and test-group counts match the
filesystem, that every relative link resolves, that ADR-0008's note names every
verb `cbs --help` exposes, and that every long option appears in the user
manual or the standalone runbook (#306).

This was not pedantry. Three times in two days a release sweep made the
documentation wrong and nothing noticed: it broke the link to this note on
three consecutive releases, it rewrote the version inside a measurement
sentence so the claim named a version it had never been run at, and it silently
matched nothing where a count's wording had drifted. The sweep now reports its
match count per file, and a sentence reporting a measurement states the version
it was measured at, updated only by re-measuring.

v0.1.126 is the pass the gate cannot do, the prose (#308): every guide and
most reference documents were read against the code. It found a recipe-author
manual that never explained how to write an `output` block or what a command
receives, an embedding guide that omitted multi-output, a determinism contract
claiming the host's compilers never reach a build, a roadmap still listing
declined CI as pending, and a native-helper review that ADR-0004 requires at
every release and that had not run for thirteen. The last is done and logged.
Where a claim concerned cixd rather than CBS, the cix maintainer was asked, and
the blocker register now says only what CBS guarantees and points at their
repository.

v0.1.127 closes the cheapest gap that was still open (#309): **the examples are
checked.** A complete recipe in the manual or the specification is fenced
` ```cbs check ` and the gate validates it (`cbs validate`, which parses and
checks a recipe and executes nothing). The first run found three of the four
complete examples invalid, the manual's first recipe and the specification's own
"complete shape" among them, all for one missing line: `format "cixpkg"` is
mandatory and has no default, and each example omitted it. So the first thing a
new user pasted from the manual was rejected with `CPDL-E3001`, and had been
since it was written on 2026-09-10. Fixed, and the "Important rules" beside that
recipe now say `format` is required. The check is opt-in because most `cbs`
blocks are deliberate fragments, and it fails closed: no tagged block, an
unknown tag, or the `cpdl` spelling of the fence is an error. The gate also now
fails if the native-helper review log's newest entry does not name the release,
since that review went unlogged for thirteen releases when nothing looked.

v0.1.130 answers a question the owner asked after the third omission in two
weeks: *why do we keep discovering omissions that are so simple?* (#315). An
output's items (`files`, `requires`, `replaces`, `license`, `abi`) are read by
four independent consumers, the parser, the validator, `explain` and the
artifact manifest, with no single list between them. #313 was the validator
never visiting them, #314 was `explain` dropping `replaces`, and `license` is
also absent from `explain`'s `outputs[]`. Nothing kept them aligned except
someone remembering. The fix is a gate: `tests/output-items-test.sh` derives the
item list from the parser and requires a row per item stating what each consumer
does, and a consumer that deliberately does not carry an item has to say why. It
is checked against behaviour (declare, build, explain, list, and try an invalid
value), not against source text, and it fails on the engines from `v0.1.129` and
`v0.1.128` exactly where the defects were. Adding an item to `output` without a
row now fails the build.

v0.1.131 applies the same gate to the package's own items (#317):
`tests/package-items-test.sh`, 17 rows, each declared, validated, explained,
built and listed, with a slot column because package items are declared in a
fixed order. It found no defect in the item set, which is why it is a gate and
not a fix; it recorded two things as decisions, that the manifest's `toolchain`
line is the compiler named in `requires` and not the `toolchain` declaration,
and that `explain` does not report a `privileged` allowance. Building the
`privileged` row did find a defect, filed as #318 and **not** fixed here: a
`privileged file` declaration that matches no staged entry, or whose mode
differs from the staged mode, is accepted, although the specification says the
path must resolve to one file and match exactly. Fixing it would make builds
that succeed today fail, so it waits for cix to say whether any recipe relies on
a conditional allowance.

v0.1.128 closes the gap that was listed last: **absences** (#310). The
specification reserves a set of keywords, so the gate now requires each to be
shown as code in the manual. The first run found five implemented constructs the
manual never mentioned: `links` with `needs` and `forbids` (used by 14 corpus
recipes), `patch`, `truncate`, the `nonempty` property, and the `checksums` and
`signature` forms of `upstream verify`. They are documented, and the
specification gained the missing prose for `links`. Written as a rule, "the word
appears" was wrong three ways before it was right: English words from the
sentence above the list, a keyword that matched ordinary prose ("links against
libarchive"), and a quoted error message in backticks. It now counts only code,
and the residual limit is recorded in the test.

Exact corpus counts were also removed from the living documents. Dating each
copy had not stopped them going stale; they now appear only in dated records.

What this does **not** do is read prose. "cixd always supplies a finalizer" or
"no corpus recipe reads standard input" can only be re-measured by a person,
and the corpus figures above went stale inside a day. Treat a statement here as
dated, and re-measure anything you are about to depend on.

## Where to read more

Each issue has a record under [`docs/reviews/`](reviews/README.md) stating the
decision, its evidence, and the acceptance criteria met: #282–#325, #329 (landed without one) and #332 cover this
run. [ADR-0038](adr/0038-multiple-package-outputs.md) carries the reasoning for
multiple outputs, including the alternatives rejected. Those records are
history — they describe the implementation at their close date.
[`docs/repository-status.md`](repository-status.md) is the authority on what
this repository owns today, and the issue tracker on what is open.
