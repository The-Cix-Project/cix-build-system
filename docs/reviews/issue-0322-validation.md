# Issue #322 validation: build finalizes an artifact that verify then refuses: payload over 1 GiB, with no reason given

Reported by cix on 2026-11-27: `rust-1.90.0-7` built, was finalized, and was
refused by `cbs verify` as `CIXPKG-E4001: artifact verification failed`. Its
header recorded a payload of 1,594,381,678 bytes.

## What the ticket said, and what was also true

Two defects: the writer and the verifier disagree about the format's limit, and
the refusal names no reason. Reading the code found a third and settled a fact
the ticket left open.

- **The limit was written nowhere.** `docs/spec/cixpkg-1.0.md` states no size
  limit. The only statement of it was two comparisons in `cbs_cixpkg_verify_tree`.
- **`build` never verifies.** Nothing in `package.c` calls the verifier, so the
  error came from a separate `cbs verify` that cix ran afterwards, exit 4. The
  writer is therefore the only protection a composer has before an artifact is
  published, and the pipeline sketch in `CLAUDE.md` that ended in "verify" was
  wrong. It is corrected.
- **The verifier had a dozen bare `return 0`s**, each a different cause.

## Fix

- **One limit.** `CBS_CIXPKG_SECTION_MAX` (2^30, in the installed header), used by
  the writer and the verifier with the same comparison, and stated in the artifact
  specification: a section, the manifest or the payload, is at most that many bytes
  before compression, exactly the limit is accepted and one more is not.
- **The writer refuses early.** `make_payload` totals the sizes the manifest
  declares and refuses before it opens the file that would pass the limit, and
  checks the real bytes after each append, so nothing past the limit is read,
  held or compressed. The manifest's own size is checked first.
- **Reasons.** `cbs_cixpkg_verify_tree_error` and
  `cbs_cixpkg_write_tree_with_flags_error` take a buffer, as `manifest.c` already
  does for its refusals; the old entry points pass none and behave as before. The
  verifier is rewritten with one cleanup path and a reason for each refusal, in
  fixed words and numbers. Nothing the artifact contains is ever echoed: a path or
  a key in a hostile artifact must not reach a diagnostic.
- **Reporting.** `verify` and `extract` print `artifact verification failed:
  REASON`, keeping the code and the prefix. A writer refusal is a packaging-policy
  refusal, so `build` reports it as `CPDL-E4007` (exit 3), like an unsafe mode.
  The consequence for cix: such a package now fails `build`, with exit 3, instead
  of building and failing `verify`, with exit 4.

## Measured

- Real sparse files through `cbs build`: 1 GiB + 1 byte is refused with
  `the payload is at least 1073741825 bytes, over the 1073741824-byte limit of a
  CIXPKG section`, no artifact written; exactly 1 GiB builds (a 33 KB artifact of
  zeros) and `cbs verify` accepts it. About 35 s of the refusal is the manifest
  hashing the sparse file, before the writer is reached; the refusal itself is
  immediate. These runs are by hand and are not in the gate.
- Two outputs, the second over the limit: refused, and the output directory is
  empty afterwards, so all-or-nothing holds.
- Corpus at `origin/main` `21d6a23b`, 2933 definitions, all validate (the
  validator is untouched).

## Evidence

`tests/cixpkg-limit-test.c`, which needs no large file: the writer is given a
manifest that only declares a size, and the verifier a small artifact with a
patched header. It asserts the writer refuses limit+1 before opening a file (the
named file does not exist, so opening it would have failed with no reason), that
the limit is a running total over two files, that exactly the limit is accepted
and leaves the reason empty, and that a refusal the writer cannot name leaves it
empty. The verifier cases produce each reason with a case that triggers it: an
unreadable file, a short one, bad magic, a wrong header length, unknown flag
bits, a manifest and a payload over the limit, a file that stops mid-frame, a
manifest and a payload that do not decompress to their declared size, both
digests, and each kind of manifest entry (file, directory, symlink, metadata,
unknown type), a file that runs past the payload, a digest mismatch, an unsafe
target, an unsafe or out-of-order path, and a payload the manifest does not
account for. A hostile path is shown not to appear in the reason. Five mutations
are each caught by a named assertion: limit+1 accepted, exactly the limit
refused, no declared-size check, no running total, an emptied reason. It passes
under `tcc -b`.

## Not done

- `list` and `diff` go through `cbs_read_verified_manifest`, which returns only
  success or failure, and still print `artifact verification or manifest listing
  failed` and `... manifest diff failed` with no reason (#327). This record first
  listed `inspect` as well; that was wrong, found when the gap was ticketed:
  `inspect` printed digests for an artifact the verifier refuses, so it does not
  verify at all, and whether it should is a question raised in #327.
- Four reasons cannot be produced by a test: the file is shorter than expected
  while reading (`ferror`), the manifest cannot be opened (`fmemopen`), the
  sections do not fit in memory, and a manifest line that is empty (a line cannot
  be empty after `fgets`). They are kept because each is a distinct way the
  function used to return 0.
- The writer's manifest-size check is not exercised in the gate, because it needs
  a manifest over 1 GiB. The verifier's equivalent is.
- Whether 1 GiB is the right limit. The ticket did not ask, and it is a format
  decision for the owner.
