# CBS user manual

This manual describes CBS v0.1.140 and the CPDL 1.0/CIXPKG v2 interfaces shipped
with that release. For an installed system, confirm the binary with
`cbs --version`; keep the executable, `libcbs.a`, and `cbs/cbs.h` from the same
release when embedding the library.

This manual takes you from a fresh CBS checkout to a verified CIXPKG package.
CBS consumes `.cbs` files written in the Cix Package Definition Language (CPDL)
and produces packages containing a deterministic manifest and compressed staged
file payload.

This is the practical, definitive guide to writing CPDL 1.0 recipes and using
the standalone `cbs` command. The [CPDL specification](spec/cpdl-1.0.md) is
the normative grammar and diagnostic reference; this manual explains how to
apply it.

### At a glance

- [Install and first recipe](#1-prerequisites)
- [Validate and inspect](#3-validate-before-building)
- [Build and package](#4-build-a-package)
- [Recipe reference](#11-recipe-reference)
- [Complete authoring workflow](#12-the-complete-authoring-workflow)
- [Security and language limits](#16-security-and-deliberate-language-limits)
- [Troubleshooting](#17-troubleshooting)
- [cixd and embedding guide](guides/cixd-embedding.md)

## 1. Prerequisites

CBS is currently built with TCC and links against libarchive, zstd, and the
platform dynamic-loader library. Standalone source-cache misses load libcurl
at runtime. On a Debian-like system, install the compiler, archive, and zstd
development packages before building; install `libcurl4` when fetching sources
directly:

```text
sudo apt install tcc libarchive-dev libzstd-dev libcurl4
```

The current checkout can also build in the project environment when the libcurl
runtime is present. Build CBS from the repository root:

```text
make
./cbs --version
```

Run the regression suite before relying on a build:

```text
make test
```

## 2. The first recipe

CPDL is declarative. A recipe declares package identity and a fixed sequence of
optional phases: `prepare`, `configure`, `build`, `check`, and `install`.
Filesystem effects must use CBS-provided roots such as `$src`, `$build`, and
`$dest`. Every phase starts in `$build`, so an out-of-tree build needs no
`cd`; enter the extracted source tree explicitly when a build requires it.

Create `hello.cbs`:

```cbs check
package "hello" {
    version "1"
    release 1
    format "cixpkg"

    build {
        mkdir "${dest}/usr/bin"
        write "${dest}/usr/bin/hello" "hello from CBS\n" chmod 0755
        require file "${dest}/usr/bin/hello" {
            exists
            contains "hello from CBS"
        }
    }
}
```

Important rules:

- Recipe files must end in `.cbs`.
- Package names use lowercase letters, digits, `+`, `.`, and `-`.
- `version` is a non-empty string and `release` is greater than zero.
- `format "cixpkg"` is required. It has no default, so a recipe without it is
  rejected with `CPDL-E3001`.
- At least one build phase is needed to produce a package.
- Commands are argument vectors, not shell command lines.
- Shell expansion, pipelines, command substitution, and ambient environment
  access are not provided.

## 3. Validate before building

`check` and `validate` are the same command under two spellings. Both accept
`--json`, and each reports its own verb in a machine-readable diagnostic, so a
script can use whichever reads better:

```text
./cbs check hello.cbs
./cbs validate hello.cbs
./cbs explain hello.cbs
```

Validation is non-executing. It does not run commands, fetch sources, inspect
the host filesystem, or resolve dependencies. Errors include the recipe path,
line, column, diagnostic code, and category.

Add `--json` to `check` or `validate` to emit one JSON diagnostic object per
error on standard error, suitable for editor and CI integration:

```sh
./cbs check hello.cbs --json
```

`explain` performs the same validation and then prints the ordered phases and
their operation counts. It is non-executing and useful for reviewing a recipe
before allowing a build. Add `--json` for a machine-readable object containing
the package identity fields, `architecture: null`, all source URLs and SHA-256
digests, dependency groups by kind, and the ordered phase names and operation
counts. Architecture is selected by `build --arch`, not declared in CPDL.

### Revising recipes without rewriting them

Use `revise` for controlled metadata or source updates while preserving every
untargeted byte of the recipe, including comments, whitespace, ordering, and
line endings:

```sh
./cbs revise recipe.cbs \
  --set version=1.2.4 \
  --set release=2 \
  --set source.main.url=https://example.invalid/source.tar \
  --set source.main.sha256=... \
  --output updated.cbs
```

Targets are `version`, `release`, `source.main.url`,
`source.main.sha256`, `source.extra.NAME.url`,
`source.extra.NAME.sha256`, and `metadata.KEY`. Metadata keys can also be
removed with `--unset metadata.KEY`. A target must identify exactly one
declaration; target names contain no `/`. Values are escaped as CPDL strings,
and a revised recipe is validated before it is written. `revise` does not
fetch sources, verify digests, or make build decisions. With no `--output`, the
revised bytes are written to standard output.

All commands that can fail also accept `--diagnostics=jsonl`. This writes one
versioned diagnostic envelope per failure to standard error, without changing
the normal human-readable output or exit status. The envelope contains the
verb, stable diagnostic code/category, message, subject, and status; located
CPDL diagnostics additionally contain the recipe path, line, and column. This
is the preferred boundary for CI, editors, and cixd rather than parsing human
text. The schema identifier is `cbs.diagnostic/v2`; it includes a common
subject/status envelope and explicit nullable phase, operation, and errno
fields.

Use `fingerprint` to compute the deterministic build-action key before
execution:

```sh
./cbs fingerprint hello.cbs --arch x86_64
```

The key includes the normalized recipe digest, CBS/CPDL/CIXPKG policy
versions, architecture, the approved command and library paths, declared input
digests, and a digest of **every executable the recipe runs**, each resolved
through the approved command path. Workspace paths and timestamps are excluded.
The embedding API also accepts named caller inputs; cixd owns cache storage and
trust decisions.

The contents of a search path are not otherwise material: CBS binds the
commands a recipe actually invokes, not every file on the path. So a key is
available for an ordinary recipe, and `build` and `fingerprint` agree on it
given the same `--arch`, `--command-path`, `--library-path`, `--input` and
`--tool-identity`, `--finalize-command`, `--prune-policy` and
`--firmware-root`. Every input that enters the key can be given to the verb,
so a key is knowable before a build. `--prune-policy` is loaded rather than
named, because the key binds the three rules it resolves to and not the file.

A recipe whose command name is interpolated or relative cannot be measured,
and the artifact then records
`build_fingerprint unavailable` with a `build_fingerprint_reason` naming the
command.

A finalizer is bound by what it is. `build` and `fingerprint` both accept
`--finalize-command CMD`, and both resolve it against the approved command
path and digest the resolved file, so two different finalizer scripts give
different keys even when the path is the same. The digest is also recorded in
the artifact as `finalizer`.

For reproducible composed environments, `build` and `fingerprint` also accept
repeatable `--tool-identity NAME@VERSION=MANIFEST_SHA256` options, which bind
the toolchain by verified manifest digest instead of resolving anything on the
host. A recipe may also declare `tools { ... }`, which binds the resolved
target of each alias. Use the same complete identity set for a precomputed
fingerprint and its build.

`cbs --help` is the complete verb and option list, and `cbs --capabilities`
emits the same surface as machine-readable JSON — the version, the API and ABI
numbers, the CPDL and CIXPKG contract versions, and every verb. A caller that
needs to know whether a feature exists reads that rather than parsing help
text.

Use `doctor` to preflight an image and recipe without executing it:

```sh
./cbs doctor hello.cbs --arch x86_64 --staged /tmp/cbs-hello
```

Doctor checks the recipe, approved command/library search policies, declared
run executables, stage sources, and caller-supplied directories. It never
fetches sources, runs phases, or mutates the workspace. Use
`--diagnostics=jsonl` when a parent process needs structured check results.

## 4. Build a package

The `--staged` value is a workspace root. Create it first; CBS creates the
`src`, `build`, `dest`, `cache`, and `tmp` directories inside it.

The path may be relative or absolute. CBS resolves a relative one against the
current directory once, before any phase runs, because the build roots are what
every confined path is checked against. Workspace paths never reach the
artifact, so the same recipe built through a relative and an absolute workspace
produces byte-identical bytes.

```text
mkdir -p /tmp/cbs-hello
./cbs build hello.cbs \
    --arch x86_64 \
    --staged /tmp/cbs-hello \
    --output hello-1-1-x86_64.cixpkg
```

The build performs these operations in order:

1. Parse and validate the recipe.
2. Prepare the CBS workspace.
3. Fetch, verify, and extract declared sources.
4. Execute declared phases in their fixed order.
5. Generate a sorted manifest from `${dest}`.
6. Compress the manifest and regular-file payload with zstd.
7. Write the CIXPKG artifact.

The target architecture is supplied by `--arch` and becomes part of the
canonical package identity and artifact name.

Inspect or compare artifacts without extracting them:

```sh
./cbs list package.cixpkg --json
./cbs diff package-a.cixpkg package-b.cixpkg
```

Both commands verify the complete CIXPKG first. `diff` returns 0 for equal
manifests, 1 for a valid difference, and 4 for corruption or another artifact
error. Its output distinguishes added (`+`), removed (`-`), and changed (`~`)
paths; the listing uses `cbs.cixpkg-list/v2` and the diff uses
`cbs.cixpkg-diff/v1` envelope for the corresponding command.

## 5. Sources and the cache

Sources are declared with one or more URLs and a SHA-256 digest:

```cbs check
package "example" {
    version "1.2.3"
    release 1
    format "cixpkg"

    sources {
        main "example" {
            url "https://example.org/example-1.2.3.tar.xz"
            url "https://mirror.example.org/example-1.2.3.tar.xz"
            sha256 "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
        }
    }

    prepare {
        require directory $src {
            exists
        }
    }
}
```

The first source must be named `main`. CBS tries URLs in declaration order.
Standalone CBS fetches `http://` and `https://` URLs with libcurl. Each download
is written to a temporary file and is accepted only after its SHA-256 matches
the recipe. Verified bytes are atomically stored under a filename equal to the
digest.

Use a shared cache with `--cache`:

```text
mkdir -p /var/cache/cbs/sources /tmp/cbs-example
./cbs build example.cbs \
    --arch x86_64 \
    --staged /tmp/cbs-example \
    --output example-1-1-x86_64.cixpkg \
    --cache /var/cache/cbs/sources
```

For an internal HTTPS endpoint with a private CA, add that CA explicitly:

```text
./cbs build example.cbs --arch x86_64 --staged /tmp/cbs-example \
    --output example-1-1-x86_64.cixpkg --ca-file /etc/cix/ca.pem
```

This preserves peer and hostname verification and does not replace CBS's
source SHA-256 verification.

The remaining build options are for callers embedding CBS in a larger system:

```text
--events human|jsonl      stream build progress to standard error; jsonl is
                          one JSON object per line. A command's end carries
                          `status` (did it meet the recipe's expectation),
                          `exit_status` (its own exit code, or -1) and
                          `signal` (what killed it, or 0)
--events-fd N             write the JSONL stream to descriptor N, which the
                          caller has already opened for writing
--events-file FILE        write the JSONL stream to FILE instead
--report FILE             atomically persist a cbs.build-report/v1 result for
                          successful and failed builds
--output-dir DIR          write one artifact per declared output, each named
                          name-version-release-arch.cixpkg. Required when a
                          recipe declares an output; --output names a single
                          artifact and is the legacy single-output form
--prune-policy FILE       apply a staged-tree prune policy (strip-debug,
                          drop-static-archives, drop-libtool-archives, one
                          per line) before the manifest is generated
--finalize-command CMD    run CMD with the staged root as its only argument
                          after the phases and before the manifest; a
                          non-zero status fails the build and the artifact
                          records that a finalization policy completed;
                          bare names use `--command-path`, never host PATH
--firmware-root DIR       bind `${firmware}` to DIR for recipes that install
                          firmware; unset leaves `${firmware}` empty
--command-path DIRS       use these colon-separated absolute command roots;
                          default is `/usr/bin:/bin`, with no ambient PATH
--library-path DIRS       use these colon-separated absolute library roots;
                          default is `/usr/lib:/lib:/usr/lib64:/lib64`
--jobs N                  bind `${jobs}` to N, a positive integer, exactly as
                          given; unset, CBS chooses it (see below)
--limit-address-space-mb N  set the address-space ceiling of every recipe
                          command to N MiB; 0 sets none, and the command
                          inherits what CBS has; default 8192
--from-phase PHASE        continue a failed build in its own workspace from
                          PHASE (see below); default: run every phase
```

`${jobs}` is the concurrency a build may use, and a recipe passes it to its tool
explicitly, as in `"-j${jobs}"`. Unset, CBS derives it from the CPU the build
may actually use: the cgroup v2 `cpu.max` quota of the process's cgroup and of
each ancestor, rounded up and taking the smallest, and the CPU affinity mask,
whichever is smaller, and 1 if neither can be read. A quota of `800000 100000`
is eight, `50000 100000` is one, and `max` says nothing, so the next source
decides. `cbs doctor` prints the value and which source decided it.
`--jobs N` is used as given and is not capped by what CBS detects, because the
composer is the one who knows what the build's sandbox allows; `--jobs 1`
restores single-threaded builds. `--jobs` belongs to `build`; `fingerprint` and
`doctor` refuse it, because the key does not depend on it. Detection is one process's view of its own
budget: when several builds share a parent cgroup's quota, each sees the whole
of it, and inside a container with no cgroup mount it sees only the affinity
mask. A composer that runs builds side by side, and so knows each one's share,
should pass `--jobs`. A value that is not a positive integer is
refused with `CBS-E1025`.

CBS caps each default for address space, file size, CPU time, open files and
processes at the corresponding hard limit it inherited. This also applies to
CPU time derived from a command timeout.

`--limit-address-space-mb N` sets the address-space ceiling for every recipe
command. The default is 8192 MiB or the inherited hard limit if lower.
Address space is not memory.
V8 and WebAssembly reserve far more than they use, about 10 GiB per WebAssembly
memory whatever its declared size, so a node build such as a yarn 4 install dies
under the default at under 1 GiB of real memory. A composer that bounds a build's
memory by cgroup, as cixd does, should pass `0`. `0` sets no limit at all and does
not set infinity: raising a hard limit needs a capability a build does not have,
so a command simply inherits what CBS has, and if CBS is itself capped, `0` leaves
that cap in place. Any other value is that many MiB, higher or lower than the
default. A request above the inherited hard limit fails before the command
runs. The child exits 125 and reports `RLIMIT_AS` and the inherited limit in
bytes on standard error. A value that is not a non-negative integer is
refused with `CBS-E1026`. Like `${jobs}` it is policy and not an input: it is not
in the build fingerprint.

`--from-phase PHASE` continues a build that failed, in the workspace it left
(`--staged`), instead of repeating it. A whole build extracts the main source
again over the kept `${src}`, which is refused, so a build that failed in
`install` could only be rerun from nothing. With the option, CBS still fetches
and verifies every source against the recipe's digest, so `${source.NAME}`
binds, but extracts none; it runs no phase before PHASE and keeps `${src}` and
`${build}` as they are. `check` always runs after `install`, so resuming at
`install` runs the check too, and resuming at `check` runs only it. PHASE must be
a phase the recipe declares, or the build is refused before any source is
fetched, with exit 3. A whole build writes `progress` in the workspace once its
sources are extracted: the digest of each source and of each phase's tokens
(comments and layout do not count). A resumed build refuses, with exit 3 and the
reason, a workspace with no such record, a source that differs from the recorded
one, and any phase that runs before PHASE and differs from the recorded one;
the phase it resumes at, and those after it, may differ, which is how a fixed
`install` is continued. The phases it runs start over whatever the failed run
left in `${build}` and `${dest}`, so a phase that must tolerate that is the
recipe's to write. Like `--jobs` it belongs to `build` and
is not in the build fingerprint.

`${jobs}` is policy and not an input to the build: it never enters the build
fingerprint, the manifest or `explain`, so `build`, `fingerprint` and a
different host agree on a recipe's key. A recipe that writes `${jobs}` into its
output, or whose build is not deterministic at higher concurrency, will differ
between hosts; before v0.1.134 `${jobs}` was 1 everywhere, so such a recipe had
never run in parallel.

`--events` and the two destination options are independent, so one build can
produce an operator-readable log and a machine-readable stream at once:

```sh
./cbs build recipe.cbs --arch x86_64 --staged /tmp/ws \
    --events human --events-fd 3  3>events.jsonl
```

Standard error keeps the human reporter and the build commands' own output;
descriptor 3 receives only JSONL. A destination always carries JSONL, because
a machine channel has no use for prose, and it works with no `--events` at all.
Giving `--events jsonl` together with a destination moves the stream to that
destination rather than writing it twice. `--events-fd` and `--events-file`
cannot be combined, and a descriptor that is not open for writing is refused
before the build starts rather than losing events part way through.

```text
--tool-identity NAME@VERSION=MANIFEST_SHA256
                          repeatable verified identities for composed tool
                          roots; use the same complete set for build and
                          fingerprint
```

Cache hits do not require network access. Source archives are extracted by
CBS's libarchive boundary; archive paths and entry types are checked before
files are exposed to the recipe. Archives that omit directory members (as
`bzip2-1.0.8.tar.gz` does) extract normally: missing parents are created, and
a directory member's mode and mtime are applied after its contents. When an
archive is refused, the `CPDL-E6001` message names the member and the rule,
for example ``source `bzip2`: member "dev/console": rejected: character
device`` or ``member "lib/foo.c": cannot create file: Permission denied``.

A symbolic-link member whose target leaves the extraction root is an exception:
the member is skipped and reported as a `CPDL-W6001` warning, and the rest of
the archive extracts normally.

```text
warning[CPDL-W6001]: source: source `edk2`: member
  "edk2-master/EmulatorPkg/Unix/Host/X11IncludeHack": skipped: symbolic link
  target `/opt/X11/include` leaves the archive root
```

Never creating the link satisfies the confinement rule exactly, so one
unreachable link — common in large upstream trees that were not written with
this constraint in mind — does not make a source unusable. The member is
genuinely absent afterwards, so a recipe that needs it fails on its own
`require`. A link named explicitly in an `extract { member … }` block is still
a `CPDL-E6001` failure, because a recipe that asked for a member by name must
get it or an error.
Before reading archive headers, CBS activates a UTF-8 `LC_CTYPE` locale from
the build environment (falling back to `C.UTF-8`/`C.utf8`). Other locale
categories are unchanged. If no UTF-8 locale is available, extraction fails
with `CPDL-E6001` instead of attempting to interpret non-ASCII archive paths
under the C locale.

## 6. Writing build phases

Use `run` for direct process execution:

```cbs
build {
    cd $build {
        run "make" {
            "-j${jobs}"
            jobs $jobs
            timeout 10m
            expect exit 0
        }
    }
}
```

Use the built-in filesystem vocabulary for package-tree operations:

```cbs
install {
    mkdir "${dest}/usr/bin"
    copy "${build}/hello" to "${dest}/usr/bin/hello"
    chmod 0755 "${dest}/usr/bin/hello"
    require file "${dest}/usr/bin/hello" {
        exists
    }
}
```

Apply one body to each item of a literal list with `each`; the bound name
substitutes in any quoted string inside the body. `stage library` ships a
runtime library from the build sandbox without naming the directory it lives
in (CBS searches the image's library layout and fails, naming the library and
every directory searched, when none holds it):

```cbs
install {
    each "lib" in { "libcap.so.2" "libcap.so.2.66" "libcrypto.so.3" } {
        stage library "${each.lib}" into "${dest}/usr/lib"
        require file "${dest}/usr/lib/${each.lib}" { exists }
    }
}
```

The body runs once per item, in order, and stops at the first failure; the
failure names the item (`while processing each `lib` item 2
(`libcrypto.so.3`)`). `each` may nest with distinct names, and `env` bindings
made inside the body last for that item only. It is expanded when the recipe
is parsed, so `explain` counts every expanded operation.

`replace`, `insert`, `write`, `copy`, `move`, `remove`, `symlink`, `extract`,
`materialize`, `stage library`, `stage file`, `stage tree`,
`require`, globbing, environment bindings, timeouts, expected exit status, and
`on_fail` diagnostics are specified in the [CPDL specification](spec/cpdl-1.0.md).

Build phases cannot access the network. Source acquisition happens before phase
execution, and undeclared host paths are rejected.

Embedders may provide optional recipe inputs with repeatable build options:

```text
cbs build recipe.cbs --arch x86_64 --staged /tmp/staged \
  --input kmod-extra=/build/extra/kmod-extra.config
```

Recipes reference an input with `${input.NAME}` or append it only when present
with `args input "NAME"` inside a `run` block. Missing optional inputs produce
no argument and do not fail the build.

## 7. Inspect, verify, and extract

Inspect recipe and optional artifact digests:

```text
./cbs inspect hello.cbs
./cbs inspect hello.cbs hello-1-1-x86_64.cixpkg
```

Verify an artifact without the recipe:

```text
./cbs verify hello-1-1-x86_64.cixpkg
```

Extract a verified artifact into a destination that does not already exist:

```text
./cbs extract hello-1-1-x86_64.cixpkg --into /tmp/cbs-hello-extracted
```

Extraction verifies the manifest, payload, and every regular-file digest before
publishing the destination. Unsafe paths and partial destinations are rejected.

For an archive where only one member is needed, select it explicitly:

```cbs
mkdir "${build}/kernel"
extract $source.kernel into "${build}/kernel" {
    member "bzImage"
}
```

Selective extraction ignores unrelated archive members while applying the same
safety checks to the selected members.

The CIXPKG format is documented in the [CIXPKG specification](spec/cixpkg-1.0.md).

## 8. Exit statuses

```text
0  operation completed successfully
2  invalid command-line usage
3  recipe, source, build, or runtime failure
4  artifact verification or extraction failure
```

Every failure carries a code, and the code's prefix says where to look:

- `CPDL-E####`, `CPDL-W####` and `CPDL-N####` are located recipe diagnostics:
  lexing, parsing, validation, runtime, source and archive failures, with their
  warnings and related notes. The specification's section 8.2 lists them.
- `CIXPKG-E####` is an artifact failure and exits 4.
- `CBS-E####` is a failure of the command itself rather than of a recipe: a
  usage error, a rejected policy file, an input that cannot be read. Section
  8.1 lists every one.

The most useful first diagnostic for a recipe is the located `CPDL-E####`
message. For a runtime failure, inspect the reported phase and the command's
expected versus actual exit status.

### 8.1 Command diagnostic codes

| Code | Exit | Meaning |
| --- | --- | --- |
| `CBS-E0000` | 3 | Reserved. The emitter substitutes it when a diagnostic is raised with no code at all, so seeing it is a defect in CBS worth reporting. |
| `CBS-E1001` | 2 | A usage error: a missing, unknown, malformed or conflicting option or argument. The message names it. |
| `CBS-E1002` | 2 | A repeated `--tool-identity` or `--input` name. |
| `CBS-E1003` | 2 | `build` was given no recipe. |
| `CBS-E1004` | 2 | `--command-path` is not a list of absolute directories free of `.` and `..` components. |
| `CBS-E1005` | 2 | `--library-path`, by the same rule. |
| `CBS-E1006` | 2 | `--finalize-command` is not executable under the approved command path, or cannot be read to identify it. |
| `CBS-E1007` | 2 | The `--prune-policy` file was rejected; the message names the rule. |
| `CBS-E1008` | 3 | `--firmware-root` is not an accessible directory. |
| `CBS-E1009` | 3 | An `--input` file is not an accessible regular file. |
| `CBS-E1010` | 2 | `--events` is neither `human` nor `jsonl`. |
| `CBS-E1011` | 3 | The event reporter could not be initialised. |
| `CBS-E1012` | 3 | The `--cache` directory is not accessible. |
| `CBS-E1013` | 3 | The `--ca-file` is not an accessible regular file. |
| `CBS-E1014` | 3 | `build` rejected the recipe, staged tree or package output. A located `CPDL-` diagnostic printed before it says why. |
| `CBS-E1015` | 2 | `package` was given no staged tree. |
| `CBS-E1016` | 2 | `package --release` is not a positive integer. |
| `CBS-E1017` | 2 | `package` needs `--name`, `--version`, `--release`, `--arch` and `--output`. |
| `CBS-E1018` | 3 | The tree given to `package` is not an accessible directory. |
| `CBS-E1019` | 3 | `package` rejected the tree or could not write the artifact. |
| `CBS-E1020` | 3 | The `--report` file could not be written atomically. |
| `CBS-E1021` | 3 | `fingerprint` could not validate the recipe or measure every build input. |
| `CBS-E1022` | 2 | `--events-fd` is not a non-negative number, is not an open descriptor, or is not open for writing. |
| `CBS-E1023` | 3 | The `--events-file` destination could not be opened or initialised. |
| `CBS-E1024` | 2 | `--output` and `--output-dir` were both given. |
| `CBS-E1025` | 2 | `--jobs` is not a positive integer. |
| `CBS-E1026` | 2 | `--limit-address-space-mb` is not a non-negative integer. |
| `CBS-E1027` | 3 | `cbs lock` refused a lockfile, or could not read it from its archive; the message names the dependency first. |
| `CBS-E4000` | 3 | A runtime operation or `check` case failed while diagnostics are machine-readable (`--diagnostics=jsonl`). The captured text of the underlying located failure is this envelope's message. |

Codes are append-only: once assigned, a code keeps its meaning, and a new
diagnostic receives a new code. `tests/docs-contract-test.sh` fails if a code in
the source is missing from this table.

## 9. Reproducibility and security

Keep the recipe, source digests, CBS version, architecture, cache provenance,
and resulting artifact together. CBS uses canonical package identity, sorted
manifest paths, fixed zstd parameters, explicit modes, and independent digest
checks to make equivalent builds comparable.

CBS never passes recipe text through a shell. `run` executes a declared program
directly. Source downloads use libcurl in-process, are restricted to HTTP/HTTPS,
and are independently verified by CBS. Build-phase network access and writes
outside CBS-owned roots are forbidden.

## 10. Standalone CBS and cixd

Standalone CBS can fetch sources, build packages, verify artifacts, and extract
them without a daemon. cixd remains useful when you need centralized transport
policy and audit logging, stronger OS sandboxing, dependency observation, or
immutable image transactions. It can supply the existing fetch-service callback
and other adapter hooks; it does not change CPDL recipe semantics.

## 11. Recipe reference

This section is the practical reference for writing a package. A complete
package has this shape:

```cbs
package "name" {
    version "upstream-version"
    release 1
    abi "17"                                # optional ABI offered to dependents
    upstream "kernel.org" {                # optional discovery parameters
        tag "v{version}"
        source "https://cdn.kernel.org/pub/linux/kernel/v{major}.x/linux-{version}.tar.xz"
        verify origin
    }

    sources { ... }                         # optional, one main source
    requires { ... }                        # optional dependency declarations
    replaces { package "old-name" }        # optional file-takeover authorization
    resources { memory "4GiB" }            # optional aggregate build need
    build_image "image-name"                # optional executor metadata
    capability "CAP_EXAMPLE"                # repeatable executor metadata
    toolchain "gcc" {                       # explicit compiler exception
        reason "why the exception is required"
    }
    tools {                                  # optional CBS-owned aliases
        compiler alias "cc"
    }
    output "name-client" {                  # optional, repeatable extra package
        files { "usr/bin/client" }
    }

    prepare { ... }
    configure { ... }
    build { ... }
    check { ... }
    install { ... }
}
```

Package items must appear in this order: identity (`version`, `release`,
`format`, optional `license` and `abi`), `upstream`, `sources`, `requires`,
execution
metadata (`build_image`, `capability`, `toolchain`, `metadata`, `tools`), then
`privileged` and `verbatim` declarations and `output` blocks, then phases.
Each phase is optional and may appear once. Empty phases are allowed
syntactically but are rarely useful. Declaration order is always `prepare`,
`configure`, `build`, `check`, `install`; CBS executes `check` after `install`
so it can verify the staged artifact.

`license` is an optional SPDX expression recorded in the artifact manifest.
`metadata { "key" "value" }` carries opaque string pairs that CBS never
interprets; both appear in `explain --json`.

`abi` declares the ABI this package offers to the packages that build against
it. It is the provider's to declare, because only the provider knows when it
changes: a library or tool whose module interface moves from 16 to 17 says so
here, and software that composes builds can then notice that something built
against 16 is now stale. It is **not** `CBS_ABI_VERSION`, which versions this
library's own structures and has nothing to do with any package:

```cbs check
package "hibr" {
    version "0.99.432"
    release 1
    format "cixpkg"
    abi "17"

    build {
        mkdir "${dest}/usr/include"
        write "${dest}/usr/include/hibr.h" "/* ABI 17 */\n"
    }
}
```

CBS only validates and reports it. The value must be a non-empty token with no
whitespace and no `/`, the same rule as `version`, and a recipe may declare at
most one. There is no constraint language and no comparison; deciding what a
change means belongs to whatever composes the builds. It appears in
`cbs explain --json` as a top-level `"abi"` and on each entry of `outputs`, and
in the artifact manifest as `metadata abi`. It is null when a recipe declares
none, so a consumer reads one shape. It is a declaration of its own rather than
a `metadata` pair because a fact that other software depends on should be
checked, not carried blind.

`resources { memory "4GiB" }` declares the aggregate memory need of the whole
build. The value must use a positive binary unit (`KiB`, `MiB`, or `GiB`), and
`cbs explain --json` reports it as bytes. CBS records and validates this
execution metadata; cixd decides whether the operator's memory ceiling can
accommodate it.

`upstream` names a release-discovery provider and may carry `tag`, `source`,
`line`, and exactly one `verify` policy. The bare form remains valid for
`kernel.org` and `gitea-releases`. `line "3.13"` is the release line a package
stays on, so discovery takes 3.13.18 and never 3.14.0: it is `any`, or one to three
dot-separated numbers, and when it is numbers the recipe's `version` must be on it
(`10.4p1` is on line `10`, `3.130.1` is not on `3.13`), or validation refuses the
recipe, which is how `cbs revise` refuses a revision to another line. It is
reported by `cbs explain` beside `tag` and `source`. Templates use
`{version}` and may use `{major}` where the provider supports it. A checksum
list URL may omit `{version}` when it covers a release directory; a signature
URL must include it. It does not
replace the pinned source URL or digest in CPDL 1.0. CBS validates and reports
the declaration but never performs discovery or network verification.
`kernel.org`, `gitea-releases`, `gitea-tags`, `github-tags`, `github-releases`,
`gnu` and `http-index` are the registered provider names; `http-index` is for a
project whose releases are the files in a web directory, and needs its block. The one `verify` policy is one of
`origin`, `signed-tag { key "..." }`, `signature "NAME" { url "..." key "..." }`
or `checksums "NAME" { url "..." key "..." }`; a `signature` URL must contain
`{version}`, and a `checksums` URL may omit it when it names a per-directory list. `build_image` and `capability` describe what an orchestrator must
provide; standalone CBS validates and reports them but cannot create an image
or grant a Linux capability. A compiler other than TCC is rejected unless the
recipe declares the matching `toolchain` exception with a non-empty reason.
A `tools` alias is materialized before phases run; its resolved target digest,
not the workspace-specific wrapper directory, participates in the build
fingerprint.

### 11.1 Values and interpolation

Use quoted strings for paths, arguments, and generated text. Use block strings
for multiline files or source edits:

```cbs
write "${build}/config.h" """
#define FEATURE 1
#define NAME "example"
"""
```

Block strings have no escapes or interpolation. Quoted strings support these
values:

```text
$name       $version       $release       $arch
$triplet    $src           $build         $dest        $jobs
$firmware   $source.NAME   $stdout.NAME
```

The `${...}` form can be embedded in a quoted string. Interpolation produces
one value; it never performs shell splitting, glob expansion, or command
substitution. Thus `"--prefix=${dest}/usr tree"` is one argument. `$source.NAME`
is available only for a declared source and only after CBS verifies all
declared sources.

The literal characters `$`, `*`, `;`, quotes, and spaces are ordinary bytes
unless they occur in the exact interpolation form. `$(...)`, `$NAME`, and
backslash-dollar are not CBS features.

### 11.2 Sources

Declare exactly one `main` source and any number of `extra` sources. Each source
has one or more ordered mirror URLs and one SHA-256 digest:

```cbs
sources {
    main "project" {
        url "https://example.org/project-1.0.tar.xz"
        url "https://mirror.example.org/project-1.0.tar.xz"
        sha256 "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    }
    extra "config" {
        url "https://example.org/project.config"
        sha256 "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789"
    }
}
```

CBS tries mirrors in order, verifies every downloaded or cached file before
exposing it, and caches verified bytes by digest. The main source is extracted
under `$src/<source-name>` when it is an archive; a non-archive main source is
preserved at `$src/<source-name>/<basename>`. An extra source remains a
verified file and must be used explicitly:

```cbs
prepare {
    extract $source.config into $build as "config-input"
    materialize $source.config to "${build}/config.raw"
}
```

`extract` is for supported archives and verified CIXPKG artifacts; CBS uses its
native CIXPKG reader for the latter and places the typed tree into the existing
destination. CIXPKG extraction does not support `as` or member selection.
`materialize` is for a regular file that must remain byte-for-byte unchanged.
Recipes cannot read arbitrary cache paths.
Use `--ca-file FILE` only when a private CA is required. TLS peer and hostname
verification remain enabled, and the recipe digest is still authoritative.

### 11.3 Dependencies

Dependencies are grouped by role and kind:

```cbs
requires {
    build {
        compiler "tcc"
        tool "make"
        headers "libfoo-dev"
        library "libfoo"
    }
    runtime {
        library "libfoo"
    }
    test {
        tool "tester"
    }
    bootstrap {
        compiler "tcc"
    }
}
```

Roles are ordered `build`, `runtime`, `test`, `bootstrap`. Dependency names
must be lowercase package-style names. Dependencies are declarations, not a
solver or version constraint language. Standalone CBS validates them and
passes the recipe to its configured build environment; it does not resolve an
image dependency graph. `compiler "tcc"` is the normal policy. For the one
currently supported exception, use:

```cbs
requires { build { compiler "gcc" } }
toolchain "gcc" { reason "Linux kbuild requires GCC extensions" }
```

For post-build inspection, `cbs_observe_dependencies` reads a little-endian
ELF64 file directly and calls its observer once for each `DT_NEEDED` library
name. It rejects non-ELF, malformed, truncated, or unsupported files and
propagates an observer failure. This is observation, not dependency solving:
an embedder can compare the observed names with the recipe’s declared runtime
libraries and report undeclared or missing requirements. Standalone CBS does
not silently resolve or install those libraries.

### 11.4 Processes and environments

`run` always names one executable followed by one argument per string:

```cbs
configure {
    cd $build {
        env "CC" = "tcc"
        run "${src}/project-1.0/configure" {
            "--prefix=/usr"
            "--disable-nls"
            timeout 10m
            expect exit 0
        }
    }
}
```

Use `env "NAME" = VALUE` at block scope for later operations, or inside a
`run` block for one command only. Environment names are POSIX portable names
in either case, `[A-Za-z_][A-Za-z0-9_]*`, so an autoconf cache variable such
as `env "ac_cv_func_posix_spawn_file_actions_addchdir" = "yes"` is the way to
correct a configure probe. `jobs $jobs` declares resource usage; it does not invent a
`-j` argument, so pass a tool-specific option explicitly when needed. It is
accounting only: CBS neither checks it against `${jobs}` nor caps it, so
whether a build runs in parallel is decided by whether the recipe passes
`${jobs}` to its tool, and how many jobs that is by `--jobs` or the detected CPU
budget.

CBS calls the executable directly. It does not invoke `sh`, `bash`, `env`,
`system`, `popen`, `execvp`, pipelines, redirections, command substitution, or
implicit `PATH` expansion. A verified upstream script such as `configure` may
be run directly because its own shebang is interpreted by the kernel. Recipe
logic must be expressed with CPDL operations, not a shell wrapper.

What a command receives is constructed, never inherited. Its environment is
exactly `PATH` (the approved command path), `SOURCE_DATE_EPOCH=0`, `CC` when the
recipe declares a compiler, and the recipe's own `env` entries; there is no
`HOME`, `LANG` or `TMPDIR`. Its standard input is `/dev/null`, so a command that
reads it sees end-of-file at once rather than blocking on whatever terminal or
console `cbs` was started from. Every descriptor above standard error is closed,
so the event channel, the events file and anything the caller left open are not
reachable from a build command. Its working directory is `$build` unless a
`cd` block says otherwise.

Each command may have one `jobs`, `timeout`, and `expect exit N` option. The
default expected status is zero. `allow_failure` is permitted only inside an
`on_fail` block and does not turn the original operation into a success.

Commands may assert, bind, or capture either output stream independently:
`expect { stderr contains "text" }`, `stderr "NAME"` (available later as
`${stderr.NAME}`), and `stderr file PATH` are the stderr equivalents of the
stdout forms. Captures are bounded at 64 KiB and the streams are not merged.

### 11.5 Filesystem operations

Use `$src`, `$build`, and `$dest` rather than host paths. Common operations are:

```cbs
prepare {
    mkdir "${build}/generated" parents chmod 0755
    write "${build}/generated/version.h" "#define VERSION 1\n"
    copy "${src}/project-1.0/LICENSE" to "${build}/LICENSE"
    move "${build}/old" to "${build}/new"
    symlink "/usr/bin/project" to "${dest}/usr/bin/project-current"
    chmod 0644 "${build}/LICENSE"
    remove tree "${build}/temporary"
}
```

`mkdir` creates missing intermediate directories by default, matching the
historical CPDL behavior. `parents` may be written to make that intent
explicit. Use `leaf` when a recipe deliberately requires every parent to
already exist.

Privileged file modes are denied by default. If a package intentionally ships
one, declare its exact staged path and mode at package scope, for example
`privileged file "${dest}/usr/libexec/ssh-keysign" mode 04711`. The declaration
and the staged file must agree: a declaration whose path is not staged, is not a
regular file, or is staged at a different mode fails the build with `CPDL-E4007`
and writes no artifact, so an allowance that no longer describes the artifact
cannot linger.

A file that must not be rewritten after the recipe's last phase is declared with
`verbatim file`, for example `verbatim file "${dest}/usr/bin/claude"`. It is for a
program the embedder's finalize would break by stripping it, such as one that finds
an application embedded in its own ELF by fixed offsets. The path must be one
non-glob path beginning `${dest}/` that names a regular file once the build has
run; `cbs explain --json` lists the declared paths as `verbatim`, relative to the
staged root, so a finalize can skip them. CBS records the file's SHA-256 after the
last phase and again after the finalize and after its own prune, and fails the
build, writing no artifact, with `CPDL-E4007` and the path and stage if the bytes
changed or the file is gone. `strip-debug` skips declared files. The declaration
changes the build fingerprint like any other part of the recipe, and an engine that
does not know the keyword refuses the recipe.

A source that holds the project's own lockfile is declared with `lock`, so the
recipe names what the project pins instead of copying every crate into itself
(ADR-0041, #334):

```cbs
lock "cargo" {
    source "vaultwarden"
    file "vaultwarden-${version}/Cargo.lock"
    into "${build}/vendor"
}
```

`file` is one path inside the source's archive (`${name}` and `${version}` are the
only variables it may use, so a `revise` of the version moves it), and `into` is
where the vendored tree goes, beneath `${build}`. `cbs lock RECIPE --source
NAME=ARCHIVE` reads each declared lock out of the verified archive and prints
`{"schema":"cbs.lock/v1","locks":[...]}` with, for every crate, `name`
(`NAME-VERSION`), `urls` (https), `checksum` as `{kind, value}` and `place`; a
composer fetches those by checksum and hands them in as it does any source, and a
refused lock exits 3 with the dependency named first on stderr, as `CBS-E1027`.
`cbs build` runs the same reader, unpacks each crate to `into/NAME-VERSION` with a
`.cargo-checksum.json`, and writes `INTO.config.toml`, a cargo source replacement
with `[net] offline = true`, which the recipe passes as `cargo build --locked
--config "${build}/vendor.config.toml"`. The manifest records each resolved crate
as `lock-source`. Stage 1 reads crates.io only and refuses a `git+` dependency,
another registry, a missing checksum, and a crate that does not unpack to one
directory named for it. `cbs lock` unpacks the lockfile into a scratch directory
under `$TMPDIR`, or `/tmp` when it is unset, and removes it; a host with no
`/tmp` of its own sets `TMPDIR`, and the refusal names the directory it tried.
directory named for it. `cbs explain --json` lists the declarations as `locks`.

`copy` is not recursive. `move` stays within the CBS filesystem and does not
fall back to copy-and-delete across filesystems. `remove tree` is required for
non-empty directories.

A trailing `allow_failure` is accepted on `copy` and `remove`, and on those
only. Both are best-effort operations over paths that may legitimately be
absent — dropping a static archive that this configuration did not build, for
example. `move` renames something the recipe has just produced, so a failure
there is a defect rather than an expected outcome, and
`move … allow_failure` is rejected at validation. Every other filesystem
operation fails the phase. Symlink targets are stored exactly as written, while
the link destination is confined. A glob selector is explicit:

```cbs
chmod 0755 glob "${dest}/usr/bin/*"
remove glob "${build}/**/*.tmp"
require glob "${build}/**/*.o" { count 3 }
```

Globs are bytewise, case-sensitive, and never traverse symlinked directories.
`*` matches within one path component; `**` matches path components. A literal
path containing `*` is not a glob unless `glob` is written.

### 11.6 Edits and assertions

Edits are exact byte operations and require an expected match count:

```cbs
prepare {
    replace "${src}/project-1.0/Makefile" {
        from "PREFIX = /usr/local"
        to "PREFIX = /usr"
        exactly 1
    }
    insert "${src}/project-1.0/config.h" {
        after "#define HEADER_H"
        write "\n#define FEATURE 1"
        exactly 1
    }
}
```

`until whitespace` (or `until line`) extends each match from the literal
`from` prefix to the next delimiter, so a flag and its argument go together
when the argument differs at every site:

```cbs
prepare {
    replace glob "${src}/libmnl-1.0.5/**/Makefile" {
        from "-Wl,--version-script="
        until whitespace
        to ""
        exactly 2
    }
}
```

Use `at line_start` to match only at the beginning of a line, or `at line N`
to match only on one-based line `N`. This keeps a shebang rewrite from
touching the same text inside a heredoc:

```cbs
prepare {
    replace glob "${src}/project-1.0/**/*.sh" {
        from "#!/bin/bash"
        at line 1
        to "#!/usr/bin/bash"
        exactly 7
    }
}
```

Named cases give checks a scratch directory and a stable name in human and
machine-readable build output:

```cbs
check {
    case "binary self-test" {
        run "${dest}/usr/bin/example" { "--self-test" }
        require file "${case.dir}/result" { exists }
    }
}
```

Cases run after `install`, so `${dest}` describes the staged artifact. Every
case runs even if another case fails; the check phase fails if any case fails.

An empty match and an unexpected count fail before mutation. Assertions include:

`truncate` keeps the bytes before the one literal `from` match and discards the
marker and everything after it, which is how to cut a generated tail off a file.
`patch` applies a unified diff stored next to the recipe, and is pinned by the
digest of the patch file, so a changed patch is refused rather than applied:

```cbs check
package "edit-demo" {
    version "1"
    release 1
    format "cixpkg"

    prepare {
        truncate "${src}/project-1.0/Makefile" {
            from "# generated below this line"
            exactly 1
        }
        patch "fix-build.patch" {
            sha256 "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
            strip 1
        }
    }
    build { write "${dest}/stamp" "built\n" }
}
```

Both are byte operations like `replace`: `truncate` takes the same `exactly N`
cardinality and fails if the marker does not occur exactly that often, and
`patch` matches context byte-for-byte with no fuzz and no reject files. A failed
count, digest, context check or write leaves the original unchanged. `strip N`
removes that many leading path components from the patch's `+++` path, as
`patch -pN` does.

```cbs
check {
    require file "${build}/output" {
        exists
        contains "expected bytes"
        same_as "${build}/reference-output"
    }
    require directory "${dest}/usr/bin" { exists }
    require symlink "${dest}/usr/lib/liblzma.so.5" {
        exists
        target "liblzma.so.5.8.3"
    }
    require config "${build}/.config" {
        CONFIG_FEATURE = y
        CONFIG_OPTIONAL = absent
    }
}
```

`nonempty` requires a regular file with at least one byte. `contains` searches
literal bytes. `same_as` compares two confined regular files byte-for-byte. `require file` matches regular files only, so assert on a
shared library's soname link with `require symlink`, whose `target` compares
the link text literally and does not require the target to exist. When an
assertion fails, the message says what the path is (`is a symbolic link;
require file matches regular files only`, `is a directory`, `points to
`liblzma.so.5.8.3`, expected `liblzma.so.5``); `does not exist` means exactly
that. Config assertions understand `y`, `m`, `n`, and `absent`,
including Linux’s `# CONFIG_NAME is not set` spelling for `n`.

`links` asserts what a built binary or library is linked against. It reads the
ELF64 dynamic-dependency (`DT_NEEDED`) entries of the file, so it checks the
staged result and not the recipe's intent. `needs` requires a library to be
present and `forbids` requires it to be absent:

```cbs check
package "link-demo" {
    version "1"
    release 1
    format "cixpkg"

    install {
        links "${dest}/usr/bin/tool" {
            needs "libc.so.6"
            forbids "libssl.so.3"
        }
    }
}
```

The names are sonames, compared literally. A failure says `artifact is missing
required library` or `artifact links forbidden library`, naming it. A
statically linked executable loads no shared library, so `forbids` passes on it
and `needs` fails with `artifact is missing required library`; it is recognized
by its headers (an executable with a loadable segment, no interpreter and no
dynamic section), and `forbids` says nothing about code the binary carries
inside itself. A file that cannot be read as an ELF64 object fails with `cannot
inspect ELF dynamic dependencies` rather than passing, because an assertion that
cannot be evaluated is not satisfied. That covers a script, a truncated file, and
a file that only looks static, such as one that names an interpreter but has no
dynamic section. To assert the same of several files, put it inside an `each`
block.

### 11.7 Several packages from one recipe

A split package — a client carved out of a larger package, or a development
set — used to need a second recipe pinning the same source and running the same
build, so the two could drift. An `output` block names part of the staged tree
as its own package instead:

```cbs
package "cix" {
    version "0.2.57"
    release 1
    format "cixpkg"
    requires { runtime { package "glibc" } }

    output "cixctl" {
        files { "usr/bin/cixctl" }
        requires { runtime { package "glibc" } }
        license "LGPL-3.0-or-later"
    }

    build { ... }
}
```

The `package` declaration is itself the main output and receives every staged
path no `output` claimed, so carving one binary out of a large package does not
mean listing the rest. An output shares the package's `version`, `release` and
architecture and carries its own optional `requires`, `license`, `abi` and
`replaces`, each at most once and checked by the same rules as on the package. A
`license` or `abi` that is empty or contains a line break is rejected with
`CPDL-E3004`, because each is written into the artifact as one manifest line. An
output's `abi` is its own and is never inherited: an output that declares none
reports null in `explain`, even when the package declares one, so a consumer
reading the entry it composed never gets another entry's value.

`files` takes exact paths, or patterns written with `glob`. A pattern without
`glob` is a validation error, and an output must claim at least one selector. An
exact path naming a directory claims that whole subtree, but a selector naming a
file does not claim the directories above it. Those directory entries stay with
the main package, because a directory entry is the only record of a
non-default mode, so carving `usr/bin/cixctl` out yields three artifacts rather
than two when the recipe also holds other files. To emit only the outputs you
named, claim everything including the directories with `files { glob "**" }`;
the main package is then not emitted.

Two outputs claiming one path is a runtime failure naming the path and both
outputs. CBS does not resolve it by declaration order, because a package's
contents should not depend on the order its outputs happen to appear in.

Build with `--output-dir DIR`, which writes one canonically named
`name-version-release-architecture.cixpkg` per output, and either every artifact
is written or none is. `--output FILE` is refused for a recipe that declares
several outputs, since one path cannot name several artifacts. Every artifact
from one build records the same `build_fingerprint`, because there was one build
action, and each is an ordinary CIXPKG that verifies and extracts on its own.
`cbs explain --json` reports an `outputs` array, main package first, before
anything is built, giving each entry's name, file selectors, `requires`,
`replaces` and `abi`. An output's `replaces` is its own and is reported on its
entry, since the files an output owns are taken over under that output's
authorization and not the main package's. The reasoning is in
[ADR-0038](adr/0038-multiple-package-outputs.md).

## 12. The complete authoring workflow

When porting a shell recipe, use this order:

1. Copy package identity, source URLs, and verified digests.
2. Convert every build tool and runtime library into `requires` entries.
3. Extract archives with `extract`; never call `tar`, `gzip`, `xz`, or a shell
   merely to unpack a declared source.
4. Convert `cd`, environment assignments, and command arguments into `cd`,
   `env`, and direct `run` operations.
5. Convert `sed`, `cat`, and generated files into exact `replace`, `insert`, and
   `write` operations.
6. Convert shell tests into `require`, `same_as`, `contains`, config, or glob
   assertions.
7. Put all install output below `$dest`; do not write directly to `/usr`,
   `/etc`, `/lib`, `/run`, or another host path.
8. Add `build_image`, `capability`, `upstream`, or `toolchain` metadata when
   the original recipe declares those policies.
9. Run `check`, then `explain`, then build in a fresh workspace.
10. Verify and extract the resulting artifact independently.

Do not translate shell loops, conditionals, command substitution, or dynamic
path discovery literally. First determine whether the behavior is a general
CBS operation, a fixed set of explicit operations, or an executor/image
responsibility. Package-specific native helpers are exceptional and require
the governance in ADR-0004.

## 13. Build outputs and provenance

The package identity is `(name, version, release, architecture)`. The
architecture comes from `--arch`; it cannot be selected by a recipe, and an
`architecture` declaration is a validation error. `architecture` and `any` are
reserved words held for a future decision about architecture-independent
packages; they have no meaning in CPDL 1.0. The usual artifact filename is `name-version-release-architecture.cixpkg`. A recipe that
declares `output` blocks emits one artifact per output into `--output-dir`
instead; section 11.7 has the rules.

`cbs list ARTIFACT` shows the provenance CBS records as `metadata` lines:
`recipe` and `recipe_sha256`, `build_fingerprint` (or `unavailable` with a
`build_fingerprint_reason`), `cbs_version`, `architecture`, `toolchain`,
`finalizer` when one ran, the `license` and `abi` when declared, and for a
recipe with `tools` the resolved `tool_policy_target`.

A recorded value or a staged path cannot contain a line break, because the
manifest is line-oriented and a line break would begin a forged line. A source
URL or a tool alias with whitespace is refused at validation. A recipe path with
a line break fails `build` with `CPDL-E4001` (`provenance: a recorded value
contains a line break`), and a staged file or directory whose name has one fails
with `CPDL-E4007` (`a staged path contains a line break`); neither writes an
artifact.

The artifact contains a sorted typed manifest and a compressed regular-file
payload. CIXPKG v2 represents regular files, directories (including empty
directories), and symbolic links. Ownership is normalized to root (`uid=0,
gid=0`), permission bits are preserved, and setuid/setgid entries are rejected.
Absolute symlink targets are image-root-relative and may be dangling; relative
targets must remain within the image root. Devices, FIFOs, sockets, and
hardlinks are rejected. Manifest paths, metadata, section digests, and
per-file digests are verified before extraction.

For reproducibility, use pinned source digests, deterministic generated files,
explicit modes, fixed package identity, and gates that check actual output
bytes rather than only exit statuses. Keep the recipe digest, source digests,
architecture, build-environment identity, and artifact digest together in the
build record.

## 14. Standalone versus orchestrated builds

Standalone CBS owns parsing, validation, source transport, workspace
confinement, phase execution, manifest generation, CIXPKG creation, verification,
and extraction. It does not resolve package graphs, create Linux namespaces,
grant capabilities, construct build images, manage signing keys, or publish to
a repository. It also does not implement image transactions: atomic image
replacement and rollback belong to the orchestrator that owns image versions.

The cixd/orchestrated path may provide fetch, sandbox, signature, transaction,
dependency, and image services through their explicit adapter boundaries. Those
services must preserve CPDL semantics: they may strengthen isolation and policy,
but may not turn a recipe into shell input or bypass source and artifact
verification.

An embedder that owns platform-wide staged-tree policy can use
`cbs_build_standalone_with_cache_policy()` with a `CbsFinalizePolicy` callback.
CBS calls it after `install` and before manifest generation; a failure aborts
the build. A successful callback sets the CIXPKG v2 finalized-policy flag, so
the artifact records that the external policy step ran. The policy is an API
input, not CPDL syntax, and recipes cannot disable it.

Embedders can also observe execution through the versioned `CbsBuildEventSink`
in the public API. It receives phase, command, source-cache, pruning,
finalization, and build-end events in sequence; event delivery is synchronous
and a rejected event stops the build. The legacy phase-only callback in
`CbsExecutionContext` remains available for phase-only consumers. For a durable
summary, consume the same
events into `CbsBuildReport` and serialize it after the build.

## 15. Quick diagnosis

`recipe must use the .cbs extension` means the input filename is not accepted.

`source ... is not cached` or a libcurl transport message means the source could
not be downloaded. Check the URL, network/TLS environment, cache permissions,
and the declared SHA-256. A wrong digest is always rejected.

`build failed` means a phase, workspace, manifest, or package write failed.
Run `check` first, confirm the workspace root exists, and inspect the located
runtime diagnostic emitted before the final summary.

`artifact verification failed` means the file is truncated, corrupted, has
been modified, uses the retired v1 format, or does not conform to CIXPKG v2.
Never extract an artifact that does not verify.

`CPDL-E4007` means the staged tree was rejected by a packaging policy after
phase execution, such as an undeclared setuid/setgid mode or unsupported entry
type. This is distinct from `CPDL-E4001`, which reports a process failure.

For the complete grammar and diagnostic contract, see the [CPDL specification](spec/cpdl-1.0.md).

## 16. Security and deliberate language limits

CBS is designed to make package builds reviewable and reproducible. A recipe
is data parsed into an AST, validated, and then executed through a small set of
typed operations. It is not a shell script with a safer default.

The following are deliberately not CPDL features:

- shell commands, command substitution, pipelines, redirections, or glob
  expansion by a process shell;
- `if`, `for`, `while`, functions, variables, arithmetic, or user-defined
  macros;
- arbitrary host-file reads or writes;
- network access from a build phase;
- implicit compiler or dependency discovery;
- recursive `copy` or unrestricted deletion;
- package dependency version solving;
- package signatures or repository publishing in standalone CBS; and
- native package-specific helpers without an approved ADR-0004 registry entry.

When a shell recipe needs one of these, decide which of three cases applies:

1. express the fixed behavior with existing CPDL operations;
2. add a general, security-reviewed CBS operation if multiple packages need the
   capability; or
3. keep it in the build-image/orchestrator layer when it is environment policy.

Do not work around the language boundary by running `bash -c`, `sh -c`, `env`,
or a generated script. CBS rejects command interpreters as recipe executables.

### 16.1 Current CIXPKG limitations

CIXPKG v2 intentionally has no extended-attribute, device-node, FIFO, socket,
hardlink, embedded signature, or v1-reader compatibility. Its digests protect
integrity; detached signatures, key revocation, and repository trust remain
orchestrator responsibilities. A package needing one
of the rejected filesystem types must use a platform-specific installation
mechanism rather than smuggling it through the artifact.

### 16.2 Standalone policy boundaries

Standalone CBS cannot grant `CAP_SYS_ADMIN`, create a named build image, or
provide firmware and other image contents. Recipes may declare `build_image`
and `capability` so an orchestrator can enforce them; `cbs check` validates and
`cbs explain` reports them. Similarly, `upstream` identifies a registered
discovery provider, but CPDL 1.0 still requires a pinned URL and SHA-256 for
the actual build.

## 17. Troubleshooting

### Recipe validation

`package declaration appears out of order` means package items are not in the
required order: identity, upstream, sources, requirements, replacements,
resources, metadata, phases.
Move the named item rather than duplicating it.

`compiler requires TCC or an explicit toolchain exception` means a dependency
declares another compiler. Use `compiler "tcc"`, or add a documented supported
`toolchain "gcc" { reason "..." }` declaration where the package genuinely
requires GCC-specific behavior.

`unknown CBS interpolation value` means the `${...}` name is not one of the
fixed values listed in section 11.1. CBS has no user-defined variables.

`source ... is not declared` means `$source.NAME` refers to a source name that
does not occur in the package’s `sources` block.

`exactly N` edit failures mean the source changed shape or the needle was
ambiguous. Inspect the fetched source and update the recipe deliberately; do
not remove the cardinality gate.

### Build and process failures

`executable could not be resolved` means the command is not in CBS’s
deterministic executable search path. Declare the tool in the build
environment, or use the verified source-relative path to an upstream script.

`make exited with status N` is a real child-process failure. Check the phase,
resolved working directory, explicit environment bindings, and arguments. CBS
does not reinterpret a nonzero status as success.

`operation timed out` means CBS terminated and reaped the command’s process
group. Reduce jobs, inspect for a deadlock, or set a justified larger timeout;
never hide it with `allow_failure` in the main phase.

`filesystem operation failed` names the path CBS acted on and the
operating-system error, and two of those errors are worth telling apart:

- `errno=20 (Not a directory)` — something that is not a directory sits where
  one is needed, for example a `write` under a path that is already a regular
  file. An ordinary mistake in the recipe or in the order of its operations.
- `errno=40 (Too many levels of symbolic links)` — a **confinement refusal**. A
  symbolic link occupies a parent position, so following it could have written
  outside the CBS roots. CBS never follows it. Treat this as a policy refusal,
  not a path typo.

A failing `symlink` names the link path it could not create, not the target
text, because the target is only the link's contents and is never resolved.

CBS also applies child resource limits before execution. Standalone defaults
cover address space, individual file size, CPU time, open descriptors, and
process count; the composer can change them through its execution context, and
`build --limit-address-space-mb` sets or removes the address-space ceiling. These
limits do not provide an aggregate disk quota, so hosted builds must enforce
workspace storage through their container or cgroup policy. Ctrl-C is forwarded
to the active command group and cleaned up through the same reaping path.

### Sources and workspace

A checksum mismatch means the bytes are not the declared source, even when the
URL is trusted. Check redirects, mirrors, proxy rewriting, and whether the
wrong release was downloaded. Delete only the affected digest cache entry and
retry after correcting the declaration.

The staged root must exist before `cbs build` starts and must be dedicated to
that build. If a previous attempt left files behind, use a new empty workspace.
The output path must be separate from the staged root. CBS creates and owns
`src`, `build`, `dest`, `cache`, and `tmp` below the workspace.

### Artifact failures

`CIXPKG-E4001` means artifact verification failed before extraction, and says why
after a colon: `artifact verification failed: the payload is 1594381678 bytes,
over the 1073741824-byte limit of a CIXPKG section`. Each section of an artifact,
the manifest and the payload, is limited to 1 GiB before compression, and `build`
refuses to write one that is larger, with `CPDL-E4007`, so a package that big is
refused when it is built and not when it is verified. Treat the
artifact as corrupt or incompatible; do not bypass verification or extract it
manually. `CIXPKG-E4003` means the destination already exists, and
`CIXPKG-E4004` means its parent does not exist. Other destination setup or
publication failures use `CIXPKG-E4002`; fix the destination and retry.
If an expected installed path is missing, inspect the staged v2 manifest and
check its entry type, mode, and target before changing the recipe.
