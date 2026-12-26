# Native helper registry

This is the authoritative registry required by ADR-0004. An empty registry is
the correct state until a helper has an approved exception record.

| Helper | Package | Approval issue | Commit | Owner | Scope | Tests | Last review |
| --- | --- | --- | --- | --- | --- | --- | --- |
| None | — | — | — | — | No package-specific native helper is currently approved. | — | 2026-10-31 |

## Review log

ADR-0004 requires a review quarterly and at every release. Each entry records
its date, the search scope, what matched, and the decision.

- 2026-12-26 (v0.1.140): the same searches again, `src/` and the grammar: no
  `helper` node kind, keyword or production (0). `lock` reads a lockfile and
  unpacks archives with the engine's own archive code and runs no native code of
  a package's; it is a language construct, not a helper. The corpus at `origin/main`
  `9936831c`, 3652 definitions across 320 packages: 0 with a `helper` operation,
  and the word in 139 recipes, down from 140 and not individually read. None
  declares `lock`. Trackers: no new native-helper ticket; #334 is a language
  construct. Decision: registry
  remains empty.
- 2026-12-23 (v0.1.139): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `ab83ea62`, 3420 definitions across 319 packages: 0 with a
  `helper` operation, and the word in 140 recipes. Not individually read: the
  count rose from 135, and every earlier entry found each occurrence to be
  ordinary prose. Trackers: #142 and #151 as assessed below, and #332, this
  repository's own ticket, which asks for a provider name and an `upstream`
  parameter and not a native helper. Decision: registry remains empty.
- 2026-11-29 (v0.1.138): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `c491e3fe`, 2968 definitions across 306 packages: 0 with a
  `helper` operation, and the word in 135 recipes, unchanged from the entry below.
  Trackers: #142 and #151 as assessed below, and #323, this repository's own
  ticket, which asks for a recipe declaration and not a native helper. Decision:
  registry remains empty.
- 2026-11-29 (v0.1.137): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `8f31d3f6`, 2966 definitions across 306 packages: 0 with a
  `helper` operation, and the word in 135 recipes, unchanged from the entry
  below. Trackers: #142 and #151 as assessed below, and #325, this repository's
  own ticket, not a helper request. Decision: registry remains empty.
- 2026-11-29 (v0.1.136): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `c263c7a8`, 2964 definitions across 306 packages: 0 with a
  `helper` operation, and the word in 135 recipes, unchanged from the entry below.
  Trackers: #142 and #151 as assessed below, and #324, this repository's own
  ticket, not a helper request. Decision: registry remains empty.
- 2026-11-29 (v0.1.135): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `21d6a23b`, 2933 definitions across 304 packages: 0 with a
  `helper` operation, and the word in 135 recipes. Not individually read: the
  count rose from 127, and every earlier entry found each occurrence to be
  ordinary prose. Trackers: #142 and #151 as assessed below, and #322 and #323,
  this repository's own tickets, neither a helper request. No cix issue was
  checked this time. Decision: registry remains empty.
- 2026-11-21 (v0.1.134): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `0cbf48ce`, 2628 definitions across 264 packages: 0 with a
  `helper` operation, and the word in 127 recipes. Not individually read: the
  count rose from 106, and every earlier entry found each occurrence to be
  ordinary prose. Trackers: #142 and #151 as assessed below, and #320 and #321,
  this repository's own tickets, neither a helper request. No open CBS issue
  matches. Decision: registry remains empty.
- 2026-11-19 (v0.1.133): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `056e97ec`, 2519 definitions across 258 packages: 0 with a
  `helper` operation, and the word in 106 recipes. Trackers: #142 and #151 as
  assessed below, and #318, this repository's own ticket, not a helper request.
  No open CBS issue and no cix issue matches. Decision: registry remains empty.
- 2026-11-19 (v0.1.132): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `844fa10b`, unchanged since the entry below, 2515 definitions
  across 258 packages: 0 with a `helper` operation, and the word in 106 recipes.
  Trackers: #142 and #151 as assessed below, and #319, this repository's own
  ticket, not a helper request. No open CBS issue and no cix issue matches.
  Decision: registry remains empty.
- 2026-11-19 (v0.1.131): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `844fa10b`, 2515 definitions across 258 packages: 0 with a
  `helper` operation, and the word in 106 recipes. Not individually read this
  time: the count rose by one from 105, and the earlier entries found every
  occurrence to be ordinary prose. Trackers: #142 and #151 as assessed below,
  and #316, #317 and #318, this repository's own tickets, none a helper request.
  No open CBS issue and no cix issue matches. Decision: registry remains empty.
- 2026-11-16 (v0.1.130): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `2da18172`, 2471 definitions across 256 packages: 0 with a
  `helper` operation, and the word in 105 recipes as ordinary prose. Trackers:
  #142 and #151 as assessed below, and #308, #309, #312, #314 and #315, this
  repository's own tickets, none a helper request. No open CBS issue and no cix
  issue matches. Decision: registry remains empty.
- 2026-11-03 (v0.1.129): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `3cb1b15`, 2138 definitions across 249 packages: 0 with a
  `helper` operation, and the word in 80 recipes as ordinary prose. This release
  adds a language keyword, `abi`, so the parser was searched too: it matches no
  native-helper construct. Trackers: #142 and #151 as assessed below, and #308,
  #309 and #312, this repository's own tickets, none a helper request. No open
  CBS issue and no cix issue matches. Decision: registry remains empty.
- 2026-10-31 (v0.1.128): the same searches again. `src/`: no `helper` node kind
  or keyword (0). Grammar: no `helper` production (0). The corpus at
  `origin/main` `2a86e7f`, 2022 definitions across 248 packages: 0 with a
  `helper` operation, and the word still in 65 recipes as ordinary prose.
  Trackers: #142 and #151 as assessed below, and #308 and #309, this
  repository's own tickets about the review process. No open CBS issue and no
  cix issue matches. Decision: registry remains empty.
- 2026-10-31 (v0.1.127): the same four searches as the entry below, re-run for
  this release because the documentation gate now fails without an entry naming
  it. `src/`: no `helper` node kind or keyword (0). Grammar: no `helper`
  production (0). The recipe corpus at `origin/main` `802e05c`, 2016 definitions
  across 246 packages: 0 with a `helper` operation; the word still appears in 65
  recipes, as ordinary prose. Trackers: #142 and #151 as assessed below, plus
  #308 and #309, which are this repository's own tickets *about* this review
  process and not requests for a helper. No cix issue matches. Decision:
  registry remains empty.
- 2026-10-31 (v0.1.126): **a lapse, then a review.** ADR-0004 requires a
  review at every release, and none was logged for the thirteen releases from
  v0.1.113 to v0.1.125: the release checklist did not list it, so it was not
  run. This entry covers that interval in one pass rather than inventing
  thirteen after-the-fact entries; the checklist now carries it. Scope and
  matches:
  - `src/`: no `helper` node kind or parser keyword (0 matches).
  - The CPDL 1.0 grammar: no `helper` production (0).
  - The recipe corpus, measured at `origin/main` `d1c6110`: 2012 definitions
    across 246 packages, **0** with a `helper` operation. The word appears in
    65 recipes, and every occurrence is ordinary prose — a cixd "helper child"
    process, a libgcc "TImode helper" compiler runtime function, an
    `LD_PRELOAD` buffering helper built inside a test — none a request for a
    CBS native helper.
  - Closed CBS issues matching "native helper": #142, the corpus audit
    already recorded here, and #151, which asked for a *general* CPDL facility
    (a list-valued `write`) on behalf of exactly one package, the kernel. One
    request from one package is below ADR-0004's two-request threshold, and it
    asked for a language operation rather than a helper, which is the outcome
    the ADR prefers. No open CBS issue and no cix issue matches.
  - Decision: registry remains empty; no generalization issue is required.
- 2026-10-09 (v0.1.112): searched `src/` for a `helper` node kind or parser
  keyword, the CPDL 1.0 grammar for a `helper` production, and the converted
  recipe corpus (1010 definitions) for a `helper` operation. No matches in any
  of the three. The two constructs the
  [corpus audit](cpdl-corpus-audit.md) judged genuinely unsupported — general
  `find`/`-exec` and ambient mtime manipulation — were answered by explicit
  recipe operations and the build systems' own facilities, so neither produced
  a helper request. §10 of the specification still lists the native `helper`
  operation as excluded. Registry remains empty; no generalization issue is
  required.
- 2026-08-28: initial registry created; searched the repository and current
  issue set. No existing native helper implementation or approved exception
  was found. No follow-up CPDL generalization issue is required yet.
