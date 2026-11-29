# ADR-0040: A staged file that must stay byte-exact

- Status: **Accepted**, 2026-11-29, on the owner's instruction, relayed through the
  box's maintainer, to get this unblocked now. The owner has seen a summary and not
  this text, and can supersede it. The platform side was confirmed by the Cix
  maintainer (section 6). Later the same day the owner was asked the plain-words
  question "is ADR-0040 as you want it: yes or no" (mark a file byte for byte, one
  path at a time, no wildcards, the build fails if packaging changes it) and
  answered "Yes continue", relayed verbatim by the box's maintainer. He has still
  not read the text itself.
- Date: 2026-11-29
- Issue: cix-build-system#323

## Context

Cix's finalize step (`--finalize-command`) strips every ELF a package stages. For
most programs that is right. Claude Code's native binary is a runtime with its
application embedded and found by fixed file offsets inside the ELF's own extent.
Measured by cix on 2026-11-28: the file staged by `install` was 371,429,904 bytes
and printed `2.1.326 (Claude Code)`; after finalize it was 371,372,712 bytes and
printed `1.4.4`, the bare runtime, because stripping moved what the runtime
locates by offset. No check on the file can tell this case apart: the data is
inside the ELF's extent, so looking for bytes after the ELF's end sees nothing.

Two things in this repository can rewrite a staged file after the recipe's last
phase, and the order is fixed (`src/package.c`, `run_build_pipeline`):

```text
phases (prepare configure build check install)
  → finalize   the composer's command, run as `CMD STAGED_ROOT`
  → prune      CBS's own policy; strip-debug runs `objcopy --strip-debug`
  → fingerprint, manifest collection, write
```

The finalize command receives the staged root as its only argument. It is told
nothing about the package, so it cannot learn from CBS which files to leave
alone. CBS's own prune policy has the same problem in a smaller form: it too would
rewrite a declared file.

CBS already has the template for an audited exception to a blanket policy.
`privileged file PATH mode MODE` names one staged path and one exact mode, allows
what the default refuses, and is refused if it matches nothing (#318).

## Decision

### 1. Syntax

```cpdl
verbatim file "${dest}/usr/bin/claude"
```

A package-level declaration, in the same position as `privileged`, repeatable,
one path each. The path must resolve to one regular file beneath `${dest}`. No
glob, no directory form: an exception is audited by reading the paths, and a
pattern would make it unauditable. A declaration that matches no staged regular
file, or names a directory or a symlink, is refused when the staged tree is
collected, with `CPDL-E4007`, as an unmatched `privileged` declaration is.

### 2. Guarantee

The bytes of a declared file in the artifact are the bytes the recipe's last
phase left. CBS records the file's SHA-256 after the last phase and before
finalize, and compares it again after finalize and after prune. If it differs at
either point the build fails with `CPDL-E4007`, names the stage and the path, and
writes no artifact. This binds the composer's finalize and CBS's own prune alike,
and any other step between the phases and the manifest, without CBS having to
know what each of them does.

### 3. Prune

`strip-debug` skips declared paths. It does not report them as modified. This is
the one change to an existing policy, and it is private to the build: the prune
entry point is not in the installed header.

### 4. Reporting

`cbs explain --json` carries the declared paths at top level as `"verbatim"`: the
paths relative to the staged root, sorted, an empty array when there are none. The
manifest does not carry them: once packaged, the per-file digest already fixes
the bytes, and nothing reads the declaration there. This is the same channel that
carries `abi`, `license` and `replaces` to cixd today.

### 5. The finalizer's contract does not change

The finalize command still receives only the staged root. cixd reads the list
from `cbs explain`, skips those paths, and passes the same recipe to `build`. CBS
does not pass the list to the command: adding an argument or environment variable
would break every finalizer that exists. A finalizer that forgets to skip a
declared file does not ship a broken program, because the comparison in section 2
fails the build.

### 6. The boundary, as the platform side confirmed it (2026-11-29)

The Cix maintainer confirmed the shape is what it asked for in #323 and answered
the four open points:

- Paths are staged-root-relative (`usr/bin/claude`), sorted. cixd's finalize,
  `daemon/policy/pkg-finalize.sh`, runs as `CMD STAGED_ROOT` and works in paths
  under that root.
- The finalize contract stays as it is. cixd already runs `cbs explain` at
  publish, reads `verbatim`, and stages the list into the build container beside
  the finalizer as a file the script reads, not through argv. An absent or empty
  list means nothing is kept.
- Failing the build is wanted: the silent failure was the bug.
- Rollout order, which is cixd's to run and is recorded here only so this ADR and
  that plan agree: (a) the CBS release with the keyword; (b) it reaches every cbs
  install, the builder, the control-plane root that parses at publish, and the
  floor; (c) a cix release whose cixd reads `verbatim` and whose finalize skips
  those paths; (d) only then does a recipe use the keyword. If (c) lags (d), the
  comparison in section 2 fails the build, which is the safe direction.

## Consequences

- **An engine that does not know the keyword refuses the recipe.** A control
  plane that runs `cbs explain` and a builder that runs `cbs build` must both be on
  the release that adds it, or a recipe that uses it fails to parse on the older
  one. This is true of every new construct, and is stated to the composer when it
  ships.
- **The artifact format and the public header do not change.** `verbatim` is a
  recipe declaration and an `explain` field. `CbsPrunePolicy` and
  `CBS_ABI_VERSION` are unchanged.
- **Cost.** One SHA-256 of each declared file after the last phase, and one more
  after finalize and after prune. Measured: about 1.3 s per pass for a 371 MB file
  on the development host, against 22.7 s for the whole build, paid only by a recipe
  that declares one.
- **What it does not do.** It does not make a file safe to strip by some other
  means, and it does not stop a recipe from declaring a file it then rewrites in
  its own phases: the guarantee starts after the last phase. It says nothing about
  files the recipe does not declare.
- **Testing.** A row in `tests/package-items-test.sh` (`explain` carries it, the
  manifest does not, and why); a focused test with a finalizer that mutates a
  declared file, one that mutates an undeclared file, and prune; the corpus
  checked for the new keyword colliding with nothing. The existing
  `tests/cli-finalize-test.sh` already has a mutating finalizer to build on. The
  end-to-end proof, a package installed in a container that then prints
  `2.1.326`, is run on the box by lab (`tools/claude-image-check`) and is not part
  of the gate.

## Alternatives rejected

- **A heuristic in finalize.** cix tried a check for bytes after the ELF's end in
  Cix 0.2.57-734. It cannot see data inside the extent.
- **A package-wide "do not finalize" switch.** Too coarse: the rest of the package
  loses stripping to protect one file.
- **A glob or directory form.** A wider exception that cannot be audited by
  reading the recipe.
- **Handing the list to the finalizer** by argument or environment. Breaks every
  existing finalizer, when `explain` is already the channel.
- **Trusting the finalizer to skip, with no check.** The failure that started this
  was silent: a program that installs and runs, and reports the wrong version.
  Failing the build is the point.

## Settled while building it

- **The declaration is in the build fingerprint**, through the recipe's own digest:
  the same recipe with and without it has different keys, and the build and
  `cbs fingerprint` agree. No separate binding is needed.
- **A skipped prune emits no event.**
- **The post-prune comparison is a backstop.** With the skip working, prune never
  touches a declared file, so the comparison fires only if the skip is broken. The
  test shows it does fire then, and cannot reach it any other way.
