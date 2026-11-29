# Issue #323 validation: A recipe cannot declare a staged file that must stay byte-exact (an embedder's finalize strips it)

Reported by cix on 2026-11-28. The design is ADR-0040, agreed with the Cix
maintainer on the platform side; the owner's go-ahead reached me through the box's
maintainer, and he has not read the ADR text. When asked afterwards, in plain words,
whether it was as he wanted it, he answered "Yes continue" (2026-11-29, relayed).

## The defect

Cix's finalize strips every ELF a package stages. Claude Code's native binary is a
runtime with its application embedded and found by fixed file offsets. Measured by
cix: the file staged by `install` was 371,429,904 bytes and printed `2.1.326 (Claude
Code)`; after finalize it was 371,372,712 bytes and printed `1.4.4`. It installs and
runs and reports the wrong version. No heuristic on the file can tell it apart: the
data is inside the ELF's own extent, so cix's check for bytes after the ELF's end
(Cix 0.2.57-734) cannot see it.

Two things in this repository can rewrite a staged file after the last phase, in a
fixed order: the composer's finalize (`CMD STAGED_ROOT`, which is told nothing else)
and CBS's own prune, whose `strip-debug` runs `objcopy --strip-debug`.

## Fix

- **`verbatim file "${dest}/…"`**, package level, rank with `privileged`, repeatable,
  one non-glob path each. `cbs_verbatim_relative_path` is the one place the path is
  derived, shared by the validator, the build and `explain`.
- **The guarantee**: CBS snapshots each declared file's SHA-256 after the last phase,
  and compares again after finalize and after prune. A change, or removal, fails the
  build with `CPDL-E4007`, naming the path and the stage, and writes no artifact. A
  declaration naming a missing path, a directory or a symlink is refused when the
  snapshot is taken. This is independent of what finalize does, so a finalizer that
  forgets to skip a file fails closed.
- **Prune skips declared files** (`cbs_prune_staged_tree_except`, private; the public
  header, `CbsPrunePolicy` and `CBS_ABI_VERSION` are unchanged).
- **`explain`**: top-level `"verbatim"`, relative, sorted, `[]` when none. The
  manifest does not carry it, since the per-file digest fixes the bytes.
- **The finalize contract does not change.** cixd reads `verbatim` from `explain` and
  stages the list into the build container beside its finalizer, not through argv.

## Measured

- **Fingerprint.** The declaration changes the build fingerprint through the recipe's
  digest, and the build and `cbs fingerprint` agree. This settled the ADR's open
  question: no separate binding is needed.
- **Cost.** About 1.3 s per hash pass for a file of the reported size (371,429,904
  bytes); the whole build was 22.7 s, 24.0 s with the declaration and no finalize.
- **Corpus** at `origin/main` `c491e3fe`, 2968 definitions, all validate, none uses
  the word.

## Evidence

`tests/verbatim-test.sh`, with a finalizer that does what a mode file says: a
finalizer that rewrites a declared file fails with exit 3, `CPDL-E4007`, naming the
file and the stage, and writes nothing; one that removes it likewise; one that
rewrites an undeclared file, or nothing, succeeds and the declared bytes are what the
recipe wrote; and the same rewrite with no declaration is accepted, so the failure is
the declaration's. A missing path, a directory and a symlink are refused. With a
`tcc -g` ELF, `strip-debug` leaves the declared one byte-identical to an unpruned
build and changes the same ELF undeclared. `explain` lists two declarations sorted
and relative, and `[]` for none. A glob, a path outside `${dest}`, `..`, a trailing
slash and an empty path are `CPDL-E3004`; a duplicate is `CPDL-E3002`. The build
and `cbs fingerprint` agree. The ELFs are all built in one workspace path, because
debug info embeds the source path and two workspaces made the same build differ.
Mutations: removing the prune skip, the post-finalize check, the regular-file rule
and the digest comparison are each caught. `tests/package-items-test.sh` has a row
for the new item (explain yes, manifest no, with the reason). The new test and the
suite also pass under `ulimit -v 8388608`.

## Not done

- **The post-prune comparison is a backstop** (ticketed as #328). With the skip working, prune never
  touches a declared file, so removing only that comparison is not caught by any
  test. It does fire when the skip is broken (the first mutation fails the build
  through it), and no other test can reach it.
- **The end-to-end proof is not run here.** lab's `tools/claude-image-check`
  (install the package in a container, print `claude --version`, expect 2.1.326)
  runs on the box once cix's finalize skips the declared paths.
- **No glob and no directory form**, by design, so the exception stays auditable.
- **A hostile or hung finalizer** is not distinguished from one that merely
  rewrote the file: the build fails either way, as it should.
