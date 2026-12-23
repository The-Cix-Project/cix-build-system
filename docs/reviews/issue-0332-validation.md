# Issue #332 validation: upstream: a release line, and a provider for a directory listing

Raised by the Cix maintainer on 2026-12-23, who relayed that the owner asked for
it, for cix#828 (packages that update themselves; cix ADR-0428). cixd already reads
both new things from `cbs explain`.

## What was asked

1. `http-index` accepted as an upstream provider name, for a project whose releases
   are the files in a web directory. CBS does no discovery, so only a name.
2. `line "TEXT"`, optional and once: `any`, or one to three dot-separated numbers;
   when numbers, the recipe's own version must be on the line; `explain` reports it
   beside `tag` and `source`; `revise` keeps it and a revision off the line is
   refused by the same rule.

## Fix

- `validate_upstream` gains `http-index` in its provider list, `line` among the
  accepted parameters, and three rules: a value is `any` or one to three
  dot-separated numbers (a number is a run of digits, so `3.`, `.3`, `3..13`,
  `1.2.3.4`, `v3`, `Any` and the empty string are refused, `CPDL-E3004`); at most
  one (`CPDL-E3002`); and, for a numeric line, the package version is on it
  (`CPDL-E3004`), where on it means equal to it or starting with it followed by a
  non-digit, one leading `v` ignored. The parser accepts `line` beside `tag` and
  `source`. The bare `upstream "http-index"` is still refused, like `gnu`, because
  the bare form is only for providers with defaults.
- `explain` writes `"line"` between `source` and `verify`, and omits the key when the
  recipe declares none, so an older consumer sees the object it always saw.
- `revise` needed no change: it validates the revised recipe, so a version off the
  line is refused with exit 3 and nothing written, and it edits only the targets it
  is given, so the line stays. Both are asserted, not assumed.
- The specification, the manual and the integration contract say so.

## Evidence

`tests/upstream-line-test.sh` and five parser fixtures. A table of versions against
lines: ten on the line and six off it, each refused for the right reason; twelve
malformed lines; a duplicate; `http-index` accepted in a block, on `gnu` too, and
refused bare; an unknown provider still `CPDL-E3006`; `explain` with the line in its
place and without it; `revise` to a version on the line (the line kept, the version
changed) and off it (exit 3, no output). It fails on the `v0.1.138` engine at the
first provider, and five of six mutations of the new rules are each caught (the
digit rule, the leading `v`, `any`, the `explain` field, the provider name). The
sixth, a four-component line allowed, changed nothing because the check it removed
was redundant with the final count; it was dead logic and was deleted. It passes
under `tcc -b`, with the parser suite at 95 cases.

Corpus at `origin/main` `ab83ea62`, 3420 definitions, all validate; 609 declare an
`upstream` block and none a `line` or `http-index`, so nothing changes until one does.

## Found on the way, and not part of the ticket

The gate had not been run on `main` since the dispatcher landed #329 on 2026-12-19.
Running it found:

- **`tests/resume-test.sh` was committed `100644`**, so `make test` stopped at it with
  `Permission denied` on any clean checkout. Fixed (`100755`).
- **`tests/fs-test.c` passed only under `umask 022`.** Under the usual per-user `0002`
  a staged library is `0664`, not `0644`, and it fails at line 530, on the `v0.1.138`
  tag as well. It now sets its own umask.
- **The engine does not set a umask, and its output depends on the builder's.**
  The same recipe built under `umask` 022, 002 and 077 records different modes in
  the artifact: a compiled executable is `0755`, `0775` or `0700`, a file made with
  `touch` `0644`, `0664` or `0600`, a directory made with `mkdir` `0755`, `0775` or
  `0700`, and the manifest digests differ. Cix builds as root under 022 so it has not
  shown, but a build system whose artifacts are meant to be byte-identical should not
  vary with the host's umask. **Not fixed here and not yet ticketed**, because the
  tracker could not be written when I found it (see below); `tests/archive-test.c`
  also fails under `umask 077` for a related reason ("an implicitly created parent
  has the wrong mode") and was left failing on purpose, since setting its umask would
  hide the same defect.

## Not done

- **The tracker was not updated.** The token I used is rejected (`401`), so I could
  not comment on or close #332, nor file the umask ticket. Reads are anonymous and
  worked.
- **#329 was not reviewed**, only run: see the release note.
- No corpus recipe exercises the new rules.
