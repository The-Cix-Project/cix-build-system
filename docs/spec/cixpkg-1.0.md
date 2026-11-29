# CIXPKG v2 binary specification

CIXPKG v2 is the only format implemented by CBS. Readers must not accept the
old v1 magic (`CIXPKG\0\1`); there are no v1 artifacts in the supported cache.

CIXPKG carries integrity digests, not authenticity signatures. Signing keys,
revocation, and approval records belong to the repository/orchestrator trust
boundary; standalone CBS has no key store and must not invent one. A signed
publication therefore signs the complete CIXPKG bytes (or its repository
metadata) externally, and the orchestrator verifies that detached signature
before installation. The format deliberately has no signature field.

All integers are unsigned little-endian. The v2 header is 352 bytes and begins
with eight bytes `CIXPKG\0\2`, followed by `u64 header_size`, `u64
manifest_size`, and `u64 payload_size`. Bytes 32–95 contain the lowercase
ASCII SHA-256 digest of the uncompressed manifest; bytes 96–159 contain the
lowercase ASCII SHA-256 digest of the uncompressed regular-file payload. Bytes
160–223 contain the UTF-8 canonical package identity, NUL-padded; an identity
longer than 64 bytes cannot be represented and is a write failure, never a
truncation. Byte 224 is a u8 metadata-flags field; bit 0
(`CBS_CIXPKG_FLAG_FINALIZED`) records that an embedder-supplied finalization
policy completed before manifest generation. Unknown flag bits are invalid.
All other header bytes are reserved and zero-filled.

The manifest is UTF-8 text. It begins with zero or more metadata lines, then
lists its entries sorted by unique path. Every entry carries an octal mode and
normalized ownership (`uid=0 gid=0`):

* metadata: `m key value\n`
* regular file: `f mode 0 0 size digest path\n`
* directory: `d mode 0 0 path\n`
* symbolic link: `l mode 0 0 target-hex path\n`

Each of the two sections, the manifest and the payload, is at most 2^30 bytes
(1 GiB) before compression, counting the payload as the concatenated bytes of its
regular files. A reader refuses an artifact whose header declares more, and a
writer refuses to produce one: the limit is one number, `CBS_CIXPKG_SECTION_MAX`,
used by both with the same comparison, so exactly 2^30 is accepted and one byte
more is not. A writer applies it to the sizes the manifest declares before it
opens a file, so it does not assemble and compress a payload it must then
discard. The limit was enforced only by the reader and written nowhere until
#322, when a package whose payload was 1,594,381,678 bytes was written and
finalized and then refused by `verify`. It is a property of this format version
and not a statement that 1 GiB is the right size; changing it is a format
decision for the owner.

A writer emits its metadata lines before the first entry. A key is a token of
at most 31 bytes; a value is the remainder of the line, at most 4095 bytes, and
must not be empty. No metadata value and no path contains a carriage return or
line feed, because either would end its own line and begin a forged one; a
writer refuses rather than escapes, and CBS fails the build. Readers accept any key and must not treat an unrecognized
one as corruption, so a later CBS release can record a new fact without a
format version; an unknown key is carried through rather than interpreted. CPDL
1.0 defines one key, `license`, written when the recipe declares one (see
`cpdl-1.0.md` §3.1). The path-ordering requirement applies to entries only.

Regular-file bytes are concatenated in manifest order. Directories, including
empty directories, have no payload bytes. Symbolic-link targets are stored
verbatim as lowercase hexadecimal bytes. Absolute targets are interpreted
relative to the assembled image root and may be dangling at package time.
Relative targets must remain within that root when resolved from the link's
parent; links that climb above the root are rejected. Devices, FIFOs, sockets,
hardlinks, and setuid/setgid modes are rejected. Other mode permission bits are
preserved. Package readers also require ownership to be exactly root and reject
unsafe modes in crafted manifests.

Readers validate magic/version, bounds, both section digests, sorted unique
paths, safe paths, entry types, ownership/modes, symlink confinement, and each
file digest before exposing an entry. A short read, overflow, digest mismatch,
unsafe path, unsafe link, or unknown type is corruption and reports
`CIXPKG-E4001`, followed after a colon by the first reason in fixed words and
numbers (a size over the limit, a digest that does not match, a manifest line
that is not a valid entry, with its line number), and never anything the
artifact contains; no partial extraction is retained. Extraction verifies the
complete artifact before writing a temporary directory, preserves file and
directory modes, preserves symlinks, and publishes the directory atomically.
The CLI reports artifact corruption as `CIXPKG-E4001`, an existing destination
as `CIXPKG-E4003`, a missing destination parent as `CIXPKG-E4004`, and other
destination preparation failures as `CIXPKG-E4002`.

Compression is fixed zstd level 19 with checksum enabled. A future format
version is required to change these parameters or add reader semantics.
