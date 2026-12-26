# ADR-0041: A recipe reads a project's own lockfile

- Status: **Accepted**, 2026-12-26, and implemented in the release that closes #334.
  Proposed 2026-12-23. The owner accepted the platform side (Cix ADR-0430,
  stage 1, "yes, go ahead with stage 1"), relayed by the Cix maintainer. The CBS
  shape below was proposed by the CBS session and agreed by the Cix maintainer for
  cixd's use the same day. The owner has not read this text.
- Date: 2026-12-23
- Issue: cix-build-system#334

## Context

A Rust package's `Cargo.lock` names every crate it builds with. A recipe today
declares each one as a source (url, sha256, unpack directory) and writes a
`.cargo-checksum.json` for it: vaultwarden's recipe carries 654 of them in 5,359
lines. The copy is wrong at the next release, so the package cannot follow its
upstream; `cbs revise` changes the main source and nothing derives the rest.

The lock is the project's own statement of what it needs, with checksums. CBS
should be the one reader of it. `cixd` fetches what CBS says and never parses a
lockfile itself.

## Decision

### 1. Declaration

```cpdl
lock "cargo" {
    source "vaultwarden"
    file "Cargo.lock"
    into "${build}/vendor"
}
```

A package-level, repeatable item. Rules decided without the archive (validation
touches nothing): the kind is known (`cargo` only); `source` names a declared
source; `file` is relative with no `..`; `into` is under `${build}`. **`into` must
be unique** among a recipe's locks; the same source may be named twice with
different `file`s (an archive holding two workspaces). `explain --json` reports a
top-level `locks` array (`kind`, `source`, `file`, `into` workspace-relative),
empty when none is declared, so a composer knows before any fetch that a second
list follows. `explain` needs no archive.

### 2. The resolver command

`cbs lock RECIPE --source NAME=ARCHIVE [--json]` reads each verified archive
read-only, writes nothing, and answers:

```json
{"schema":"cbs.lock/v1","locks":[{"kind":"cargo","source":"vaultwarden",
 "file":"Cargo.lock","into":"build/vendor","entries":[
 {"name":"serde-1.0.190","origin":"registry",
  "urls":["https://static.crates.io/crates/serde/serde-1.0.190.crate",
          "https://crates.io/api/v1/crates/serde/1.0.190/download"],
  "checksum":{"kind":"sha256","value":"<64 lowercase hex>"},
  "place":"serde-1.0.190"}]}]}
```

Entries are sorted by name. `name` is `NAME-VERSION`, which is also the directory,
so it is stable and unique within a lock. `place` is relative to `into`. The kind
is carried because other lockfiles use other checksums; stage 1 accepts `sha256`
and refuses any other by name. `origin` is `registry` in stage 1; `git` is the
reserved room for the next stage and is refused now. A refused lock exits 3
(ADR-0008); bad usage 2.

### 3. What stage 1 reads and refuses

Reads crates.io's registry (`registry+https://github.com/rust-lang/crates.io-index`)
entries. Skips a package with no `source` (the project's own workspace and path
dependencies, which have no checksum). Refuses, by name and with the dependency
and url where there is one:

- a `git+` source: the message names the dependency and its url, since that is
  what a person sees when a package stops;
- any other registry; a missing checksum; a checksum that is not 64 lowercase hex;
- a name or version outside `[A-Za-z0-9._+-]`, or one starting with `.` or `-`
  (it becomes a path);
- the same `NAME-VERSION` twice with different checksums; two entries for one
  directory;
- a `file` that leaves the archive (resolved through the archive's own entries,
  with symlinks not followed); a lock over 16 MiB; more than 8192 entries (the
  composer's ceiling).

Two versions of one crate are normal and are two directories.

### 4. The build uses the same resolver

The build resolves the locks with the code `cbs lock` runs. Each entry is a source
in everything but its declaration: taken cache-first by sha256 through the same
`cbs_prepare_sources` seam and fetch service, verified, with no network in the
build. CBS then unpacks each crate to `into/NAME-VERSION`, refusing one whose
single top directory is not exactly `NAME-VERSION` or that writes outside it (the
checksum proves the bytes are the lock's, not that they are well behaved), and
writes beside each crate what cargo needs offline: `.cargo-checksum.json`
`{"files":{},"package":"<sha256>"}`.

CBS also writes the cargo source-replacement file the recipe passes with
`--config`, named from `into` so two locks do not collide
(`${build}/vendor` → `${build}/vendor.config.toml`). It points `crates-io` at the
directory and sets `[net] offline = true`. The file stays visible in the recipe
because the recipe names it.

### 5. Manifest and fingerprint

Each resolved crate is one manifest line, `m lock-source NAME FIRST-URL KIND:VALUE`,
sorted, through `cbs_manifest_line`. The lockfile is inside a declared source whose
checksum the fingerprint already binds, so the resolved set follows from it.

## Consequences

- A cargo recipe shrinks to the main source, one `lock`, and the build commands;
  `cbs revise` of the main source moves every crate with it.
- A package-level item: it needs a row in `tests/package-items-test.sh`, a
  fixtures pair, a manual example, and its codes in the specification and the
  manual (new `CPDL-E3xxx` for validation, `CBS-E10xx` for the command).
- Git dependencies (tuwunel: 12, with 2 submodules) are not decided here. They
  stay declared sources the recipe names, and the `origin` field is where they
  come in.
- Proof: vaultwarden 1.37.5 (654 entries, every one `registry+`), rebuilt from a
  short recipe; the lock and tree layout are also tested on small fixtures with
  every refusal above.
