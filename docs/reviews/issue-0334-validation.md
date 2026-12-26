# Issue #334 validation: Read a project's own lockfile: one resolver for the sources it pins (cix ADR-0430, stage 1: cargo)

Raised by the Cix maintainer on 2026-12-23, who relayed that the owner accepted Cix
ADR-0430 for stage 1 ("yes, go ahead with stage 1"). The spelling and the command
were left to CBS; the shape was agreed with the Cix maintainer before any code
(ADR-0041), and cixd's side is written against it.

## What was asked

1. A declaration that a source holds a lockfile, of which kind, where in the archive,
   and where the vendored tree goes; reported by `explain` without an archive.
2. A command that resolves it from the verified archive and answers in JSON: a
   stable unique name, urls, a checksum with its kind, and a place.
3. The build uses the same resolver, takes each crate by checksum as a declared
   source is taken, with no network, and lays out what cargo needs offline.
4. The manifest records each resolved crate.
5. Refusals, by name, for what a stage 1 lock may not hold; room for git later.

## Fix

- `lock "cargo" { source file into }`, a repeatable package item (ADR-0041): the
  parser, the validator (kind, one each of the three, a declared source, `file` a
  relative path using at most `${name}` and `${version}`, `into` one plain path
  beneath `${build}`, `into` unique) and `explain`'s `locks` array.
- `src/lock.c`: the Cargo.lock reader (crates.io only, both registry spellings),
  the unpack of one crate and the offline configuration. `cbs lock` and the build
  both call it, so what a composer fetches is what the build asks for.
- The build appends the resolved crates to a second source set that goes through
  the same cache-first, verify-by-digest preparation as declared sources; nothing
  is fetched by the build itself.
- `CBS-E1027`, `lock-source` manifest lines, the specification, the manual, the
  integration contract, ADR-0008's note, the coverage matrix.

## Evidence

`tests/lock-test.sh` builds small crate archives and a project archive on the spot:
the declaration, `explain` with and without a lock, the answer's schema and exact
entry, a `+` in a version in both urls, sorting, the project's own package skipped,
an archive named `.src`, nine refusals each naming the dependency first and printing
nothing, a build that vendors two crates and writes the checksum file and the
configuration, the manifest lines, and a crate with the wrong top directory.
Eight fixtures; a row in `tests/package-items-test.sh`. Run on the real vaultwarden
1.37.5 archive: 654 entries, all checksums in the existing recipe. `cargo build
--locked --offline` built a project from the laid-out tree.
