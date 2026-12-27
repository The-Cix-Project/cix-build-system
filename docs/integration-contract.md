# CBS and cixd integration contract

This contract applies to CBS v0.1.x releases. The executable, static library,
and public header must be taken from the same release tag; callers should
check `cbs --version` before relying on the CLI or public API surface.

This is the initial integration boundary for CPDL 1.0. cixd is the parent and
container owner; CBS is the build engine inside that container. CBS does not
need an HTTP client or an outbound daemon connection.

The supported first slice is process-based: cixd creates the container,
invokes `cbs`, and consumes its artifact and optional JSONL event stream. CBS
also ships a static `libcbs.a` and public header for deliberate direct
embedding, but it does not ship a shared object, plugin manifest, or dynamic
plugin loader.

## Before execution

cixd reads the recipe with `cbs explain RECIPE.cbs --json`. The result supplies
the package identity, source URLs and SHA-256 digests, dependency groups, and
ordered phase operation counts. cixd uses those facts to select the build
image, compose tools, resolve identity, and populate its cache.

The `upstream` field is always an object when declared:
`{"provider":"gitea-tags","tag":"v{version}","source":"...",`
`"verify":{"method":"origin"}}`. Bare declarations are represented with
null `tag`, `source`, and `verify` fields, so cixd has one stable shape. A
declared release `line` (#332) is a `"line":"3.13"` string between `source` and
`verify`, and the key is absent when the recipe declares none, so a consumer that
predates it sees the object it always saw. The provider `http-index` is a name
only: CBS performs no discovery.

For controlled recipe maintenance, cixd or another operator-facing tool may
invoke `cbs revise`. It is a pure, validated byte-preserving transform for
version/release, source coordinates and checksums, and opaque metadata. CBS
does not fetch or trust the new source during revision; the resulting recipe
must still pass the normal `check` and `explain` gates before a build.

`requires` item keywords are an open, embedder-defined vocabulary. CBS carries
each keyword through verbatim as the dependency `kind`; it does not silently
translate or reject an unknown kind as long as the dependency name is valid.
The `package` kind is the explicit spelling for a package identity reference,
while `library` remains a soname/library assertion.

The optional `replaces` declaration is reported by `cbs explain --json` as a
`replaces` array of package names. It authorizes cixd to permit file ownership
takeovers from exactly those packages; CBS does not perform dependency solving
or installation ownership checks itself.

The optional `resources { memory "SIZE" }` declaration is reported as
`resources.memory` in bytes. The value is the aggregate need of the complete
build, not a per-process limit. CBS validates and reports it; cixd applies its
operator-configured ceiling and decides whether to admit the build.

## Build invocation

```text
cbs build RECIPE.cbs --arch ARCH --staged WORKSPACE --output ARTIFACT --cache CACHE
```

Every CLI verb that can fail accepts `--diagnostics=jsonl`. It emits one
`cbs.diagnostic/v2` JSON object per diagnostic on standard error, preserving
the stable CPDL/CIXPKG code, category, subject, status, and (when available)
recipe location. This is the machine-readable failure boundary for cixd and
CI; human output remains the default and exit statuses remain independent.

For process-level embedders, `cbs build` also accepts
`--finalize-command CMD`. CBS invokes `CMD WORKSPACE/dest` after the recipe
phases and before manifest/package creation; a non-zero exit rejects the build
and no artifact is written. The command is executed directly, without a shell.

The workspace may be a relative path. CBS resolves it to an absolute root once
before any phase runs, so an embedder that invokes CBS from an arbitrary working
directory does not have to pre-resolve it, and the resolution cannot reach the
artifact. The same applies to the library entry points.

CBS validates and plans the recipe, executes its phases, runs the embedder
finalization policy, computes the typed manifest, and writes/verifies CIXPKG v2.
The container has no network requirement: source fetching is cache-first.

Recipes can declare CBS-owned compiler tool policy:

```text
tools {
    compiler alias "cc"
}
```

CBS resolves the compiler once using the approved command path, materializes
the alias directory before phases begin, and prepends it to the child
PATH for the whole build. The resolved target and effective alias policy are
recorded in package provenance. A recipe `PATH` override is rejected; the
composer supplies the command-path policy.

The build fingerprint records the resolved target digest for each declared
alias, not the workspace-specific wrapper directory. Consequently,
`cbs fingerprint` can compute the same key before materialisation, and the
report and packaged provenance remain identical to that precomputed key, given
the same `--arch`, `--command-path`, `--library-path`, `--input` and
`--tool-identity`, `--finalize-command`, `--prune-policy` and
`--firmware-root`. Every input that enters the key can be given to the verb, so
a key is knowable before a build with no exceptions to remember (#305).

`${jobs}` is the one thing that varies by host and is deliberately not in that
key. It is the concurrency the build may use: `build --jobs N` sets it exactly,
and unset, CBS derives it from the cgroup v2 `cpu.max` quota and the CPU
affinity mask of its own process (#320). That is one process's view, so a
composer that runs several builds under one shared quota, or inside a container
with no cgroup mount, should pass `--jobs` from the budget it holds. `--jobs` is
`build` only; `fingerprint` and `doctor` refuse it, since the key does not
depend on it.

A recipe may declare staged files that must reach the artifact byte for byte,
`verbatim file "${dest}/usr/bin/claude"` (ADR-0040, #323). `cbs explain --json`
reports them as a top-level `verbatim` array, relative to the staged root, sorted,
`[]` when there are none, and that is the only channel: the finalize command is
still run as `CMD STAGED_ROOT` and is not told. A composer's finalize should skip
those paths. If it changes or removes one anyway, or CBS's own prune does, the
build fails with `CPDL-E4007`, names the path and the stage, and writes no
artifact. An engine that does not know the keyword refuses a recipe that uses it,
so the engine that runs `explain` at publish and the engine that runs `build` must
both be on a release that has it before any recipe declares one.

A package may declare that a source holds the project's own lockfile, `lock
"cargo" { source … file … into … }` (ADR-0041, #334). `cbs explain --json` reports
each as an entry of a top-level `locks` array (`kind`, `source`, `file`, `into`
relative to the workspace), an empty array when there are none; `explain` needs no
archive. After the main archive verifies, `cbs lock RECIPE --source NAME=ARCHIVE
[--source …]`, one `--source` per archive, answers with `{"schema":"cbs.lock/v1",
"locks":[{…,"entries":[{"name","origin","urls","checksum":{"kind","value"},
"place"}]}]}`, sorted by name, `urls` https only (the first is recorded). The
archive is read by content, so a download named `.src` works. A composer fetches
each entry by its checksum into the cache `cbs build` is given (`--cache`, files
named by SHA-256), exactly as for a declared source, because the build has no
network of its own: a crate that is neither cached nor handed in stops the build,
naming it. A refused lock exits 3 with the dependency named first on stderr
(`CBS-E1027`) and prints nothing on stdout. The manifest carries one `metadata
lock-source NAME URL sha256:VALUE` line per resolved crate.

CBS lowers each default resource ceiling to the inherited hard limit if needed.
An explicit request above it fails with the resource name and inherited value
on standard error. The default address-space ceiling is 8192 MiB before this
adjustment. Address space is not memory. V8 and WebAssembly
reserve about 10 GiB per WebAssembly memory however little they use, so a node
build fails under the default at under 1 GiB resident (#324). A composer that
bounds builds by cgroup should pass `build --limit-address-space-mb 0`, which
sets no limit and leaves the command with what CBS has; any other value is that
many MiB. Neither is in the build key.

A build kept after a failure (the composer's `--staged` workspace) is continued
with `build --from-phase PHASE`, where PHASE is the phase the event stream shows
failing (#329). CBS verifies the sources again but does not extract them, and
runs `check` after a resumed `install`. The workspace's `progress` file records
the sources and phases of the run that extracted it; a resume is refused, exit 3
with the reason, when the workspace has none, a source differs, or a phase
before PHASE differs. An undeclared PHASE is refused with exit 3.

The key binds each executable the recipe runs by digest, resolved through the
approved command path; it does not hash the rest of the path. A firmware root
and a tool directory are bound by content.

A finalizer is bound by **what it is**, not merely as having run. For
`--finalize-command` CBS digests the command it resolved, so two different
finalizer scripts yield different keys even at the same path — which matters
because a composer's finalizer path is typically fixed while its content
changes release to release. A library embedder passes the identity to
`cbs_build_standalone_with_finalizer()` or
`cbs_build_standalone_outputs_with_finalizer()`: an absolute path is digested,
and any other string is bound verbatim, which is how an in-process callback
declares itself.

An embedder that supplies a finalize callback and no identity gets **no key**:
the artifact records `build_fingerprint unavailable` with the reason
`finalizer-unidentified`. Binding a marker instead would leave a material
input out of a key that looks complete. The finalizer's identity is also
recorded in the artifact as `finalizer`, so a stored artifact says what
finalized it.

Embedders can use `cbs_build_standalone_with_cache_policy()` to supply the
finalizer. They can register `CbsBuildEventSink` to receive versioned,
synchronous `build-begin`, source cache, `phase-begin`, `command-begin`,
`command-end`, `phase-end`, `artifact-finalized`, and `build-end` events while
the build is running. This is the
preferred integration path for cixd: it can forward events to terminal or web
UIs without scraping recipe output. The legacy phase-only callback in
`CbsExecutionContext` remains available for phase-only consumers.

A descriptor an embedder hands CBS does not reach recipe commands. CBS closes
every descriptor above standard error between `fork` and `execve`, so the
`--events-fd` channel, the `--events-file` handle and any descriptor the parent
left open are not inherited by a build command (#301, v0.1.121). An embedder
can therefore pass an event descriptor without it becoming writable by the
build it is reporting on.

Standard input is constructed too: a recipe command gets `/dev/null`, not
whatever CBS was given (#304, v0.1.123). There is no exception. The reason is a
measured failure rather than tidiness — in a cixd build container the inherited
fd 0 is `/dev/console`, where a command that reads it blocks until the daemon's
stall watchdog kills the build, giving a timeout that points away from its
cause. `/dev/null` makes it an immediate EOF. It is redirected rather than
closed, because a closed descriptor 0 is taken by the child's first `open()`.

A process-level embedder does not have to choose between an operator log and a
structured stream. `--events human|jsonl` selects the reporter on standard
error, and `--events-fd N` or `--events-file FILE` writes the JSONL stream to a
channel of the caller's own:

```text
cbs build RECIPE.cbs --arch ARCH --staged WORKSPACE --output ARTIFACT \
    --events human --events-fd 3
```

A forking parent opens the descriptor, passes it as `N`, and reads events while
standard error keeps the human reporter and the build commands' own output. The
destination always carries JSONL and needs no `--events` of its own; combining
`--events jsonl` with a destination moves the stream there instead of
duplicating it. The two destination options are mutually exclusive, and a
descriptor that is closed or not open for writing is a usage refusal (exit 2,
`CBS-E1022`) before the build begins, so a caller never gets a successful build
that silently reported nothing. CBS duplicates the descriptor, so closing its
reporter never closes one the parent still owns. `--report` continues to
aggregate the same events alongside either destination.

A `command-end` carries three numbers, and they answer different questions.
`status` is whether the command met its recipe's expectation: a command the
recipe declared `expect exit 3` carries `status` 0 when it exits 3.
`exit_status` is the command's own exit code, or -1 when it did not exit;
`signal` is the terminating signal, or 0. Until v0.1.118 only `status` was
carried, so a command killed by a signal and one that exited 2 were
indistinguishable — both reported 1 and nothing else. CBS's own timeout and
interrupt kills populate `signal`, so a consumer can report a build's failed
command as killed rather than merely failed. Adding the fields raised
`CBS_ABI_VERSION` to 5.

CBS event callbacks are synchronous and may reject an event; CBS then fails the
build closed. Event strings and pointers are valid only for the callback
duration, and sequence numbers are monotonically increasing within a build.

That last property was broken until v0.1.117: a phase or `cd` block executes in
a copy of the execution context, and the counter lived in the copy, so a
`phase-end` carried a number lower than the commands inside its own phase and
the next phase reissued numbers already used. A consumer that dropped any event
whose sequence did not advance lost every `phase-end`. One counter now belongs
to the build and every copy advances it, which required a new
`CbsExecutionContext` field and so `CBS_ABI_VERSION` 4 — rebuild an embedder
against the matching header.

The counter advances whether or not a sink is attached, so a build numbers its
events identically either way. Command logs are named from it, which is why
`CBS_LOG_DIR` with no sink previously named every log `command-1.log` and kept
only the last.
The `cbs_build_event_jsonl()` and `cbs_build_event_human()` sinks provide
reusable output adapters, but presentation and transport remain cixd concerns.

For opt-in command retention, set `CBS_LOG_DIR` to an existing directory. CBS
writes one mode-0600 log per command and includes its path in command events;
the default is no command log and unchanged child output behavior.

Callers that need a persisted summary can initialize `CbsBuildReport`, use
`cbs_build_report_consume()` as the event sink, and serialize it after the
build with `cbs_build_report_write_json()`. The report aggregates phase and
command counts, cache decisions, source fetches, timings, observed resource
use, output sizes, artifact path, and final status.

Build callers may pass `--prune-policy FILE` (or the equivalent policy API)
after phase execution and before manifest generation. The policy file accepts
`strip-debug`, `drop-static-archives`, and `drop-libtool-archives`. Every
modification or removal is emitted as a structured prune event with its path,
rule, and recovered bytes; rules that match no paths emit an explicit
`prune-rule` event. Reports aggregate the prune file and byte totals.

Kernel-oriented embedders may pass `--firmware-root DIR`; recipes consume the
validated root as `${firmware}`. A recipe that uses that value without a
caller-supplied directory fails before execution. The embedding API exposes the
same `firmware_root` field on `CbsExecutionContext`. Curated kernel
configuration composition is available through `cbs_kconfig_merge()`: it
accepts only `CONFIG_*` assignments in `y`, `m`, or `n` form (including
`# CONFIG_* is not set`), applies fragment overrides deterministically, and
rejects arbitrary shell/configuration text.

## Several packages from one recipe

A recipe may declare `output` blocks and so emit several packages from one
source and one build (ADR-0038). `cbs explain --json` reports an `outputs`
array — always, main first, so there is one shape to read — giving each
output's name, its file selectors, its own `requires`, its own `replaces` and
its own `abi`. An orchestrator therefore knows what a recipe provides before
building it, and which packages' files each output is authorized to take over:
a path an output owns is authorized by that output's `replaces`, not the main
package's, and an output that declares none reports an empty array.

`cbs build --output-dir DIR` writes one canonically named
`name-version-release-arch.cixpkg` per output. `--output FILE` is refused when
a recipe declares more than one, since one path cannot name several artifacts.
Either every artifact is written or none is. A library embedder calls
`cbs_build_standalone_outputs()`, which takes that directory where the
single-artifact entry point takes a file; it is the same build, so the
single-artifact entry point keeps its signature and is simply refused for a
multi-output recipe.

Every artifact records the same `build_fingerprint`, because there was one
build action: that shared value is what says these artifacts came from one
build and cannot have drifted from each other. Each carries its own identity
and digest, and one `artifact-finalized` event is emitted per output. The
report carries `output_count` and leaves `artifact`/`artifact_digest` empty
when that exceeds 1, because one path cannot stand for N without looking
complete — the stream enumerates them.

Approval is the repository's concern. CBS's part is that the fingerprint is in
every artifact's metadata and the digests are in `explain` and the events, so
an approval naming the action can be checked against each artifact.

The recipe path an embedder gives `cbs build` is recorded verbatim as
`metadata recipe`, and the manifest is line-oriented, so a path containing a
line break fails the build with `CPDL-E4001` and writes no artifact. A staged
path containing one fails with `CPDL-E4007` for the same reason.

## The ABI a package offers

A package may declare the ABI it offers to the packages that build against it
(`abi "17"`, #312), because only the provider knows when it changes.
`cbs explain --json` reports it as a top-level `"abi"` and as `"abi"` on each
`outputs` entry, and an installed artifact records it as `metadata abi`. It is
null when a recipe declares none. The main entry reports the package's own
value, and an output reports its own or null, never the package's: an output
with no declaration has none, so reading the entry you composed cannot return
another entry's ABI.

CBS validates the string (a non-empty token with no whitespace and no `/`) and
reports it. It does not compare, constrain or solve: whether a consumer built
against 16 is stale now that its provider offers 17, and what to do about it, is
the orchestrator's decision. Read it from `explain`, which is available before a
provider's artifact is fetched or installed, and so before the decision that
depends on it. Do not confuse it with `CBS_ABI_VERSION`, which governs consumers
that link `libcbs.a`.

## Ownership

cixd owns discovery, dependency/image composition, cache population, container
creation, repository authentication, publication, signing, transactions, and
rollback. CBS owns CPDL validation, phase execution, finalization callback
ordering, manifest/CIXPKG creation, verification, and extraction.

The first integration therefore needs no HTTP/OpenAPI client in CBS, second
recipe parser, CBS-owned namespace, or CBS-owned transaction layer.
