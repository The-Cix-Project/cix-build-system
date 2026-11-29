# Issue #324 validation: A build command's address space is capped at 8 GiB with no way to raise it: node/V8 builds cannot run

Reported by cix on 2026-11-29: a Grafana front-end build (`grafana-frontend`,
yarn 4.18.1 on node 24.21.0, 2,611 packages) died with "Committing semi space
failed" at 1,452 requests, with a heap of tens of MB.

## The defect

`exec.c` applies `RLIMIT_AS` to every recipe command, 8192 MiB by default, from
`context->limits.address_space_mb`, and nothing in the CLI or the standalone entry
points ever sets that field, so the ceiling could not be changed by anyone. The
specification said an embedder "may provide lower ceilings"; there was no path for
an embedder to do even that.

## The cause, measured

Not the heap. On node 23.11.1 under `ulimit -v 8388608`, `node
--max-old-space-size=8192` runs (an expectation that it would fail was wrong). The
cause is WebAssembly, which V8 gives a guard region of about 10 GiB per memory
however small its maximum:

```text
cap 8 GiB    -> 0 memories    (a single 64 KiB memory fails: RangeError)
cap 16 GiB   -> 1 memory
cap 32 GiB   -> 3 memories
no cap       -> 64 memories
```

cix confirmed the mechanism on the real build: yarn 4 does its zip work through
libzip compiled to WebAssembly, in the main process and in its task-pool workers.
Inside the build, `RLIMIT_AS` was `(8589934592, 8589934592)`, virtual size about
8.3 GiB throughout and peak resident memory 0.9 GiB.

## What was tried first, and did not work

`NODE_OPTIONS=--disable-wasm-trap-handler` makes a WebAssembly memory work under
the 8 GiB cap on node 23, in the main process, a child process and a worker thread,
and needs no CBS change, so it was offered first. On the real build, node 24.21, it
got less far (358 requests) and died with "Grow wasm code space Allocation failed":
V8 drops the guard region but still reserves WebAssembly code space. A recipe
cannot raise the ceiling itself, because a hard limit needs `CAP_SYS_RESOURCE` and
a build has none. So the composer must.

## Fix

- `build --limit-address-space-mb N`: N MiB, higher or lower than the default, and
  `0` for none. A value that is not a plain non-negative integer is `CBS-E1026`,
  exit 2; the parser is shared with `--jobs`, which now uses the same function.
- `0` sets no limit at all and does not set infinity. A child then inherits what CBS
  has, which is what cixd wants. A mutation that set `RLIM_INFINITY` instead fails
  the test under a capped composer, which is the case that shows why.
- `limits.address_space_mb` may be `CBS_LIMIT_UNLIMITED`, and two new entry points,
  `cbs_build_standalone_with_limits` and `cbs_build_standalone_outputs_with_limits`,
  take it with `jobs`. The existing entry points are unchanged and no layout
  changed, so `CBS_ABI_VERSION` did not.
- The default stays 8192 MiB, so nothing changes unless a composer passes it. Like
  `${jobs}` it is policy and not a build input; the fingerprint is the same at the
  default, a higher value, a lower one and `0`, and equals `cbs fingerprint`.
- The specification, the manual, the integration contract, ADR-0008's note and
  `docs/library.md` say the composer owns the ceilings and may remove this one.

## Evidence

`tests/limit-option-test.sh` asserts what a child reads in its own
`/proc/self/limits`, and not what the parser stored: the 8 GiB default, 16384 and
4096 in both spellings, 2048 in last position after `--events`, `0` equal to what
the composer has, `0` under a composer capped at 8 GiB still 8 GiB, a lower value
under that composer honoured, seven bad values refused with `CBS-E1026` and no
artifact, and the fingerprint unchanged. It fails on the v0.1.135 engine at the
first explicit value. It passes under `tcc -b`.

## Not done

- A value above a cap CBS itself inherited fails the command with `process exited
  with status 125; expected 0`, which says nothing of why. The cause is the child's
  `setrlimit` failing. Unchanged here; ticketed as #326.
- Only the address-space ceiling is a composer option. File size, CPU time,
  descriptors and processes are still the defaults for the CLI; nobody has asked.
- The real Grafana build was not run against this change. cix measured the failure
  and has the one-line option to try; lab's end-to-end check runs once a build
  exists.
