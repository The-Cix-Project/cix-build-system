# CPDL and CBS test coverage

The default make test gate uses small deterministic tests. New CPDL or CLI
features must add focused success and failure assertions to this matrix.

| Surface | Test coverage |
| --- | --- |
| Lexing, parsing, validation, locations, JSON diagnostics | parser-validation.sh and invalid fixtures |
| Run argv, environment, optional inputs, jobs, expected exit, timeout, and limits | exec-test.c and argv.cbs |
| on_fail, allow_failure, continuation, and primary errors | runtime-test.c and failure.cbs |
| env, cd, mkdir, copy, move, remove, symlink, write, chmod, stage library, and globs | fs-test.c and filesystem.cbs |
| Filesystem failures propagate, name the path acted on, and distinguish a confinement refusal from a collision; allow_failure applies only where the grammar offers it | fs-test.c and the move-allow-failure invalid fixture |
| extract (including selective members) and configuration assertions | extract-test.c and extract.cbs |
| materialize: success, and its refusals -- undeclared reference, undeclared path, source symlink, non-regular source, escaping destination | fs-test.c |
| Archive safety: refused member paths, skipped escaping symlinks, and the selected-member exception | archive-test.c |
| Archive format probing: text is an ordinary file, supported formats are archives, unsupported-but-parseable formats are refused | archive-test.c |
| replace (literal and until), insert, require kinds, and assertion diagnostics | edit-assert-test.c, edit-assert.cbs, and invalid fixtures with .expect text |
| each expansion, nesting, scoped env, and item-naming failures | each-test.c, each.cbs, invalid each-* fixtures, and explain counts in cli-build-test.sh |
| Sources, mirrors, checksums, cache, and fetch failures | source-test.c and fetch-test.c |
| CIXPKG, corruption, modes, links, round trip, and reproducibility | package, typed-package, fuzz, and repro tests; upstream-smoke-test.sh rebuilds zstd and compares bytes |
| validate, check, explain, inspect, build, verify, extract, help, and version | cli-contract-test.sh and cli-build-test.sh |
| Event reporters, event destinations (--events-fd/--events-file), redaction, logs, and metrics | observability-test.sh |
| Event sequence numbers are monotonic and distinct across phases; command log names are unique and independent of the sink | observability-test.sh and observability-sequence.cbs |
| command-end carries the exit code or terminating signal, in both sinks | observability-test.sh with the failure and timeout fixtures |
| A command inherits no descriptor above stderr: not the event stream, not one the composer leaked | descriptor-hygiene-test.sh |
| A command's stdin is /dev/null, not whatever CBS was given | descriptor-hygiene-test.sh |
| Two different finalizers give different keys; the verb predicts a finalizer build; an unidentified callback refuses a key | finalizer-identity-test.sh and policy-test.c |
| The verb predicts a build using --firmware-root or --prune-policy, in both option forms, and refuses what a build refuses | fingerprint-parity-test.sh |
| Documentation counts, links, verbs, options, diagnostic codes and the native-helper review log match the source and the filesystem | docs-contract-test.sh |
| Every documentation example tagged `cbs check` validates; an unknown tag, a `cpdl` fence, or no tagged example at all is a failure | docs-examples-test.sh |
| Every keyword the specification reserves is shown as code in the manual | docs-contract-test.sh |
| Every word the parser accepts is listed in the specification's section 2.4 | docs-contract-test.sh |
| `abi`: validated (empty, whitespace, newline, duplicate, out of order, in an output), reported by `explain` at the top level and per output, null when absent and never inherited by an output, recorded as `metadata abi` per artifact through both manifest writers | parser-validation.sh, cli-contract-test.sh, multi-output-test.sh and package-test.c |
| An output's own `license`, `requires` and `replaces`: empty, newline, duplicate and invalid names are refused | parser-validation.sh |
| Every item the parser accepts inside an output has a row stating what the validator, `explain` and the manifest do with it, a "no" gives its reason, and the rows are checked against real behaviour; a new item with no row fails the gate | output-items-test.sh |
| The same table for the package's own items: 17 rows, each checked by validating, explaining, building and listing a recipe that declares the item, with an invalid value that must be refused; `architecture` is checked directly and `output` is the other table | package-items-test.sh |
| A line break in a recorded manifest value: a recipe path containing one fails the build and writes no artifact, and a source URL or tool alias with whitespace is refused at validation | manifest-line-test.sh, `source-url-newline` and `tool-alias-newline` fixtures |
| A `privileged` declaration must match one staged regular file at its exact mode: a missing path, a different mode, setuid bits that differ, a directory and an undeclared setuid file are each refused with no artifact | privileged-declaration-test.sh |
| One CIXPKG section limit shared by the writer and the verifier: the writer refuses a payload over it from the sizes the manifest declares, before opening a file, as a running total; exactly the limit is accepted by both and one byte over by neither; and every reason the verifier gives (header, sizes, frame, digests, each kind of manifest entry, path order, accounting) is produced by a case that triggers it and never echoes the artifact | cixpkg-limit-test.c |
| `verbatim file` (ADR-0040): `explain` reports the declared paths relative to the staged root and sorted, `[]` when none; a finalizer that rewrites or removes a declared file fails the build with `CPDL-E4007` and no artifact, one that touches an undeclared file or nothing does not, and the same rewrite without a declaration is accepted; strip-debug skips a declared ELF while stripping the same ELF undeclared; a missing path, a directory and a symlink are refused; glob, outside-`${dest}`, `..`, directory and empty paths are `CPDL-E3004` and a duplicate is `CPDL-E3002`; the build and `cbs fingerprint` agree | verbatim-test.sh, package-items-test.sh |
| `lock` (ADR-0041, #334): the declaration validates (kind, one each of source/file/into, a declared source, relative file path, `into` beneath `${build}`, `into` unique); `explain` reports `locks`, `[]` when none; `cbs lock` lists the crates a Cargo.lock pins, sorted, with checksum kind and https urls, skipping the project's own package, from an archive named `.src`; crate names and versions each pass at 64 characters and are refused at 65 with `CBS-E1027`; every refusal names the dependency first and exits 3 with no output; the build takes crates by checksum from the cache, unpacks each, writes `.cargo-checksum.json` and the offline configuration, records `lock-source` in the manifest, and refuses a crate with the wrong top directory | `tests/lock-test.sh`, fixtures `lock-*`, `tests/package-items-test.sh` |
| The address-space ceiling: the default is 8 GiB, `--limit-address-space-mb` raises or lowers it in both spellings and in last position, `0` sets no limit so a child inherits what the composer has, including when the composer is itself capped (never infinity), bad values are `CBS-E1026`, and the build fingerprint does not move | limit-option-test.sh |
| Continuing a failed build: `--from-phase` in both spellings and in last position runs from the named phase in the kept workspace without extracting the sources again (a whole build over it is refused), runs `check` after a resumed `install`, refuses an undeclared phase, a changed earlier phase, a changed source and a workspace with no record, still verifies the source digest, and a symlink two directories down survives | resume-test.sh |
| `upstream "http-index"` and `line "TEXT"` (#332): the provider is accepted in a block and not bare; a line is `any` or one to three dot-separated numbers, once; a version must be on a numeric line (equal, or followed by a non-digit, one leading `v` ignored) and is refused otherwise with `CPDL-E3004`; `explain` reports the line beside `source` and omits it when undeclared; `revise` keeps it and refuses a version off it with no output | upstream-line-test.sh, parser fixtures `upstream-line-*` |
| `${jobs}`: `--jobs` in both spellings and in last position, bad values refused with `CBS-E1025`, the default is a positive integer equal to what `doctor` reports, and the build fingerprint is the same at two values and as `cbs fingerprint` | jobs-option-test.sh |
| The CPU budget: `cpu.max` rounded up, `max` and noise saying nothing, the smallest quota over a cgroup's ancestors, a hybrid-hierarchy line ignored, `..` refused, and an affinity list counted | jobs-test.c |
| `links` on a static executable: `forbids` passes and `needs` fails with `CPDL-E4005`; a file that only looks static (an interpreter, a shared or relocatable object, nothing loadable, a table past the end) is still refused | observe-test.c, fs-test.c |
| `replaces` in `explain`: the top level, the main entry (the package's) and each output (its own); an output that declares none reports `[]` and never another's names | multi-output-test.sh |
| `links`: a missing needed library, a present forbidden one, an absent forbidden one, and a non-ELF file with its `Exec format error` diagnostic | fs-test.c |
| Embedding seams, dependency observation, and policy callbacks | seams-test.c, observe-test.c, and policy-test.c |
| Workspace preparation, format rejection, and relative/absolute workspace equivalence | workspace-diagnostic-test.sh |
| Several outputs from one recipe: the partition, per-output license and requires, canonical names, one shared fingerprint, per-output determinism, and the overlap and single-path refusals | multi-output-test.sh, multi-output.cbs, output-overlap.cbs, and the invalid output-* fixtures |
| Every test writes under its own TMPDIR-aware root and removes it | tests/temp.h, used by every C test; shell tests clean up with a trap |
| Every in-repository migrated recipe parses and validates | make recipe-test |
| The self-hosting pin names one release, matches its archive tag, and never runs ahead of VERSION | recipe-metadata-test.sh on cbs.cbs |

The CLI contract test asserts output and representative failure exit statuses.
Focused C tests assert operation results and diagnostic codes. The zstd package
qualification builds zstd twice and requires byte-identical artifacts; it is
included in make test and can use a caller-supplied CBS_UPSTREAM_CACHE
directory. The migration drafts that preceded the converted corpus were
deliberately not shipped as fixtures; their findings are recorded in the
corpus audit.
