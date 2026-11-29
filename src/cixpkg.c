/* CIXPKG v2 compression, verification, extraction, and serialization. */
#define _POSIX_C_SOURCE 200809L

#include "cbs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zstd.h>

#define CIXPKG_MAGIC "CIXPKG\0\2"
/* Identity occupies header bytes 160-223; byte 224 is the metadata flags. */
#define CIXPKG_IDENTITY_MAX 64
#define CIXPKG_FLAG_FINALIZED CBS_CIXPKG_FLAG_FINALIZED

/* Record why a section or an artifact was refused and return 0.  Every phrase is
 * fixed text and numbers: an artifact is hostile input, so nothing it contains,
 * a path or a key, is ever echoed into a diagnostic. */
static int refuse(char *error, size_t error_size, const char *format, ...) {
    va_list arguments;

    if (error != NULL && error_size > 0) {
        va_start(arguments, format);
        vsnprintf(error, error_size, format, arguments);
        va_end(arguments);
    }
    return 0;
}

/* Parse an octal mode retained in the typed manifest. Manifest construction
 * applies the privileged-file allowlist before this reader sees the mode. */
static int parse_mode(const char *text, unsigned *mode) {
    char extra;
    return sscanf(text, "%o %c", mode, &extra) == 1 &&
           *mode <= 07777U;
}

/* Check that a relative symlink remains inside the package root. */
static int safe_link_target(const char *relative, const char *target) {
    const char *p;
    int depth = 0;
    if (target[0] == '/')
        return 1;
    for (p = relative; *p != '\0'; ++p)
        if (*p == '/')
            ++depth;
    for (p = target; *p != '\0';) {
        const char *start = p;
        size_t length;
        while (*p == '/')
            ++p;
        start = p;
        while (*p != '\0' && *p != '/')
            ++p;
        length = (size_t)(p - start);
        if (length == 0 || (length == 1 && start[0] == '.'))
            continue;
        if (length == 2 && start[0] == '.' && start[1] == '.') {
            if (depth == 0)
                return 0;
            --depth;
        } else {
            ++depth;
        }
    }
    return 1;
}

static int decode_link_target(const char *hex, char *target,
                              size_t target_size) {
    size_t length = strlen(hex), i;
    if (length % 2 != 0 || length / 2 >= target_size)
        return 0;
    for (i = 0; i < length; i += 2) {
        unsigned value;
        if (sscanf(hex + i, "%2x", &value) != 1 || value == 0 || value > 255)
            return 0;
        target[i / 2] = (char)value;
    }
    target[length / 2] = '\0';
    return 1;
}

/* Store one little-endian 64-bit header field. */
static void put64(unsigned char *p, uint64_t value) {
    size_t i;
    for (i = 0; i < 8; ++i)
        p[i] = (unsigned char)(value >> (i * 8));
}

/* Load one little-endian 64-bit header field. */
static uint64_t get64(const unsigned char *p) {
    uint64_t value = 0;
    size_t i;
    for (i = 0; i < 8; ++i)
        value |= (uint64_t)p[i] << (i * 8);
    return value;
}

/* Read a complete file into a newly allocated byte buffer. */
static int read_blob(const char *path, unsigned char **data, size_t *size) {
    FILE *file;
    long length;
    *data = NULL;
    *size = 0;
    file = fopen(path, "rb");
    if (file == NULL || fseek(file, 0, SEEK_END) != 0 ||
        (length = ftell(file)) < 0 || fseek(file, 0, SEEK_SET) != 0) {
        if (file != NULL)
            fclose(file);
        return 0;
    }
    *data = malloc((size_t)length == 0 ? 1 : (size_t)length);
    if (*data == NULL ||
        fread(*data, 1, (size_t)length, file) != (size_t)length ||
        fclose(file) != 0) {
        free(*data);
        *data = NULL;
        return 0;
    }
    *size = (size_t)length;
    return 1;
}

/* Append one regular-file payload to the concatenated payload buffer. */
static int append_blob(unsigned char **data, size_t *size, size_t *capacity,
                       const char *path) {
    unsigned char *part;
    size_t part_size, needed;
    if (!read_blob(path, &part, &part_size) || part_size > SIZE_MAX - *size) {
        free(part);
        return 0;
    }
    needed = *size + part_size;
    if (needed > *capacity) {
        size_t next = *capacity == 0 ? 4096 : *capacity;
        while (next < needed) {
            if (next > SIZE_MAX / 2) {
                free(part);
                return 0;
            }
            next *= 2;
        }
        *data = realloc(*data, next);
        if (*data == NULL) {
            free(part);
            return 0;
        }
        *capacity = next;
    }
    memcpy(*data + *size, part, part_size);
    *size = needed;
    free(part);
    return 1;
}

/* Concatenate regular-file bytes in canonical manifest order.  The payload is
 * refused as soon as it passes CBS_CIXPKG_SECTION_MAX, the size the verifier
 * accepts, and before the file that would pass it is opened, so an artifact that
 * could never be read is not built, compressed and finalized first (#322). */
static int make_payload(const char *manifest, const char *root,
                        unsigned char **payload, size_t *payload_size,
                        char *error, size_t error_size) {
    FILE *file;
    char line[8192], type, mode[32], digest[65], relative[4096], path[4096];
    unsigned long long size, declared = 0;
    size_t capacity = 0;
    /* Keep an addressable zero-length payload so its digest is well-defined
     * for a caller-assembled tree containing directories only. */
    *payload = malloc(1);
    if (*payload == NULL)
        return 0;
    *payload_size = 0;
    file = fopen(manifest, "rb");
    if (file == NULL)
        return 0;
    while (fgets(line, sizeof(line), file) != NULL) {
        if (line[0] != 'f')
            continue;
        if (sscanf(line, "f %31s %*u %*u %llu %64s %4095[^\n]", mode, &size,
                   digest, relative) != 4 ||
            size > SIZE_MAX ||
            snprintf(path, sizeof(path), "%s/%s", root, relative) >=
                (int)sizeof(path))
            goto failure;
        if (size > CBS_CIXPKG_SECTION_MAX ||
            declared + size > CBS_CIXPKG_SECTION_MAX) {
            declared = size > CBS_CIXPKG_SECTION_MAX ? size : declared + size;
            refuse(error, error_size,
                   "the payload is at least %llu bytes, over the %llu-byte "
                   "limit of a CIXPKG section",
                   declared, (unsigned long long)CBS_CIXPKG_SECTION_MAX);
            goto failure;
        }
        declared += size;
        if (!append_blob(payload, payload_size, &capacity, path))
            goto failure;
        if (*payload_size > CBS_CIXPKG_SECTION_MAX) {
            refuse(error, error_size,
                   "the payload is %llu bytes, over the %llu-byte limit of a "
                   "CIXPKG section",
                   (unsigned long long)*payload_size,
                   (unsigned long long)CBS_CIXPKG_SECTION_MAX);
            goto failure;
        }
    }
    if (ferror(file) || fclose(file) != 0) {
        free(*payload);
        *payload = NULL;
        return 0;
    }
    return 1;
failure:
    fclose(file);
    free(*payload);
    *payload = NULL;
    return 0;
}

/* Compress one uncompressed CIXPKG section with zstd. */
static int compress_blob(const unsigned char *input, size_t input_size,
                         unsigned char **output, size_t *output_size) {
    size_t bound = ZSTD_compressBound(input_size);
    *output = malloc(bound == 0 ? 1 : bound);
    if (*output == NULL)
        return 0;
    *output_size = ZSTD_compress(*output, bound, input, input_size, 19);
    if (ZSTD_isError(*output_size)) {
        free(*output);
        *output = NULL;
        return 0;
    }
    return 1;
}

/* Write a complete CIXPKG v2 header, manifest section, and payload section.
 * `error`, when given, receives why a refusal happened if it was one the writer
 * can name; it is left empty otherwise. */
int cbs_cixpkg_write_tree_with_flags_error(const char *manifest,
                                           const char *root,
                                           const char *package_path,
                                           const char *identity,
                                           unsigned flags, char *error,
                                           size_t error_size) {
    unsigned char *manifest_data = NULL, *payload = NULL;
    unsigned char *manifest_compressed = NULL, *payload_compressed = NULL;
    size_t manifest_size, payload_size, manifest_compressed_size,
        payload_compressed_size;
    unsigned char header[352];
    char manifest_digest[65], payload_digest[65];
    FILE *file;
    size_t identity_length;
    int ok = 0;
    if (error != NULL && error_size > 0)
        error[0] = '\0';
    if (!manifest || !root || !package_path || !identity ||
        !read_blob(manifest, &manifest_data, &manifest_size))
        goto cleanup;
    if (manifest_size > CBS_CIXPKG_SECTION_MAX) {
        refuse(error, error_size,
               "the manifest is %llu bytes, over the %llu-byte limit of a "
               "CIXPKG section",
               (unsigned long long)manifest_size,
               (unsigned long long)CBS_CIXPKG_SECTION_MAX);
        goto cleanup;
    }
    if (!make_payload(manifest, root, &payload, &payload_size, error,
                      error_size) ||
        !cbs_digest_text((char *)manifest_data, manifest_size,
                         manifest_digest) ||
        !cbs_digest_text((char *)payload, payload_size, payload_digest) ||
        !compress_blob(manifest_data, manifest_size, &manifest_compressed,
                       &manifest_compressed_size) ||
        !compress_blob(payload, payload_size, &payload_compressed,
                       &payload_compressed_size))
        goto cleanup;
    memset(header, 0, sizeof(header));
    memcpy(header, CIXPKG_MAGIC, 8);
    put64(header + 8, sizeof(header));
    put64(header + 16, manifest_size);
    put64(header + 24, payload_size);
    memcpy(header + 32, manifest_digest, 64);
    memcpy(header + 96, payload_digest, 64);
    if (flags & ~CIXPKG_FLAG_FINALIZED)
        goto cleanup;
    header[224] = (unsigned char)flags;
    /* Identity occupies bytes 160-223. Truncating a longer identity would
     * make two packages share one name, and writing it past 223 would
     * overwrite the flags byte and produce an artifact this reader rejects,
     * so an identity that does not fit is a write failure. */
    identity_length = strlen(identity);
    if (identity_length > CIXPKG_IDENTITY_MAX)
        goto cleanup;
    memcpy(header + 160, identity, identity_length);
    file = fopen(package_path, "wb");
    if (file != NULL &&
        fwrite(header, 1, sizeof(header), file) == sizeof(header) &&
        fwrite(manifest_compressed, 1, manifest_compressed_size, file) ==
            manifest_compressed_size &&
        fwrite(payload_compressed, 1, payload_compressed_size, file) ==
            payload_compressed_size &&
        fclose(file) == 0)
        ok = 1;
    else if (file != NULL)
        fclose(file);
cleanup:
    free(manifest_data);
    free(payload);
    free(manifest_compressed);
    free(payload_compressed);
    return ok;
}

/* Write a CIXPKG v2 artifact and set approved metadata flags. */
int cbs_cixpkg_write_tree_with_flags(const char *manifest, const char *root,
                                     const char *package_path,
                                     const char *identity, unsigned flags) {
    return cbs_cixpkg_write_tree_with_flags_error(
        manifest, root, package_path, identity, flags, NULL, 0);
}

/* Write a CIXPKG v2 artifact without embedder metadata flags. */
int cbs_cixpkg_write_tree(const char *manifest, const char *root,
                          const char *package_path, const char *identity) {
    return cbs_cixpkg_write_tree_with_flags(manifest, root, package_path,
                                            identity, 0);
}

/* Verify the entire artifact before exposing identity or manifest entries.
 * `error`, when given, receives the first reason the artifact was refused: fixed
 * text and numbers only, never anything the artifact contains. */
int cbs_cixpkg_verify_tree_error(const char *package_path, char *identity,
                                 size_t identity_size, char *error,
                                 size_t error_size) {
    unsigned char *data = NULL, *manifest = NULL, *payload = NULL;
    size_t size, manifest_compressed_size, payload_compressed_size, written;
    uint64_t manifest_size, payload_size;
    char digest[65];
    FILE *file = NULL;
    unsigned long line_number = 0;
    int result = 0;

    if (error != NULL && error_size > 0)
        error[0] = '\0';
    if (!read_blob(package_path, &data, &size)) {
        refuse(error, error_size, "the file cannot be read");
        goto done;
    }
    if (size < 352) {
        refuse(error, error_size,
               "the file is %llu bytes, shorter than the 352-byte header",
               (unsigned long long)size);
        goto done;
    }
    if (memcmp(data, CIXPKG_MAGIC, 8) != 0) {
        refuse(error, error_size, "the header is not a CIXPKG v2 header");
        goto done;
    }
    if (get64(data + 8) != 352) {
        refuse(error, error_size, "the header length is not 352");
        goto done;
    }
    if ((data[224] & ~CIXPKG_FLAG_FINALIZED) != 0) {
        refuse(error, error_size, "the header sets unknown flag bits");
        goto done;
    }
    manifest_size = get64(data + 16);
    if (manifest_size > CBS_CIXPKG_SECTION_MAX) {
        refuse(error, error_size,
               "the manifest is %llu bytes, over the %llu-byte limit of a "
               "CIXPKG section",
               (unsigned long long)manifest_size,
               (unsigned long long)CBS_CIXPKG_SECTION_MAX);
        goto done;
    }
    payload_size = get64(data + 24);
    if (payload_size > CBS_CIXPKG_SECTION_MAX) {
        refuse(error, error_size,
               "the payload is %llu bytes, over the %llu-byte limit of a "
               "CIXPKG section",
               (unsigned long long)payload_size,
               (unsigned long long)CBS_CIXPKG_SECTION_MAX);
        goto done;
    }
    manifest_compressed_size =
        ZSTD_findFrameCompressedSize(data + 352, size - 352);
    if (ZSTD_isError(manifest_compressed_size) ||
        manifest_compressed_size > size - 352) {
        refuse(error, error_size, "the manifest is not a complete zstd frame");
        goto done;
    }
    payload_compressed_size = size - 352 - manifest_compressed_size;
    manifest = malloc((size_t)manifest_size + 1);
    payload = malloc((size_t)payload_size == 0 ? 1 : (size_t)payload_size);
    if (manifest == NULL || payload == NULL) {
        refuse(error, error_size,
               "there is not enough memory to hold the declared sections");
        goto done;
    }
    written = ZSTD_decompress(manifest, (size_t)manifest_size, data + 352,
                              manifest_compressed_size);
    if (ZSTD_isError(written) || written != (size_t)manifest_size) {
        refuse(error, error_size,
               "the manifest does not decompress to its declared size");
        goto done;
    }
    if (!cbs_digest_text((char *)manifest, written, digest) ||
        memcmp(data + 32, digest, 64) != 0) {
        refuse(error, error_size, "the manifest digest does not match");
        goto done;
    }
    written = ZSTD_decompress(payload, (size_t)payload_size,
                              data + 352 + manifest_compressed_size,
                              payload_compressed_size);
    if (ZSTD_isError(written) || written != (size_t)payload_size) {
        refuse(error, error_size,
               "the payload does not decompress to its declared size");
        goto done;
    }
    if (!cbs_digest_text((char *)payload, written, digest) ||
        memcmp(data + 96, digest, 64) != 0) {
        refuse(error, error_size, "the payload digest does not match");
        goto done;
    }
    if (identity != NULL && identity_size != 0) {
        size_t copy = identity_size - 1;
        if (copy > CIXPKG_IDENTITY_MAX)
            copy = CIXPKG_IDENTITY_MAX;
        memcpy(identity, data + 160, copy);
        identity[copy] = '\0';
    }
    file = fmemopen(manifest, (size_t)manifest_size, "rb");
    if (file == NULL) {
        refuse(error, error_size, "the manifest cannot be opened for reading");
        goto done;
    }
    {
        char line[8192], type, mode_text[32], entry_digest[65], relative[4096];
        char previous[4096] = {0};
        unsigned long long entry_size;
        unsigned uid, gid, mode;
        size_t offset = 0;
        int have_previous = 0;
        while (fgets(line, sizeof(line), file) != NULL) {
            ++line_number;
            if (sscanf(line, "%c", &type) != 1) {
                refuse(error, error_size, "manifest line %lu is empty",
                       line_number);
                goto done;
            }
            if (type == 'f') {
                if (sscanf(line, "f %31s %u %u %llu %64s %4095[^\n]", mode_text,
                           &uid, &gid, &entry_size, entry_digest,
                           relative) != 6 ||
                    !parse_mode(mode_text, &mode) || uid != 0 || gid != 0) {
                    refuse(error, error_size,
                           "manifest line %lu is not a valid file entry",
                           line_number);
                    goto done;
                }
                if (entry_size > (unsigned long long)payload_size ||
                    entry_size > payload_size - offset) {
                    refuse(error, error_size,
                           "manifest line %lu declares a file that runs past "
                           "the payload",
                           line_number);
                    goto done;
                }
                if (!cbs_digest_text((char *)payload + offset,
                                     (size_t)entry_size, digest) ||
                    strcmp(digest, entry_digest) != 0) {
                    refuse(error, error_size,
                           "the file entry on manifest line %lu does not match "
                           "its digest",
                           line_number);
                    goto done;
                }
                offset += (size_t)entry_size;
            } else if (type == 'd') {
                if (sscanf(line, "d %31s %u %u %4095[^\n]", mode_text, &uid,
                           &gid, relative) != 4 ||
                    !parse_mode(mode_text, &mode) || uid != 0 || gid != 0) {
                    refuse(error, error_size,
                           "manifest line %lu is not a valid directory entry",
                           line_number);
                    goto done;
                }
            } else if (type == 'l') {
                char target_hex[8192], target[4096];
                if (sscanf(line, "l %31s %u %u %8191s %4095[^\n]", mode_text,
                           &uid, &gid, target_hex, relative) != 5 ||
                    !parse_mode(mode_text, &mode) || uid != 0 || gid != 0) {
                    refuse(error, error_size,
                           "manifest line %lu is not a valid symlink entry",
                           line_number);
                    goto done;
                }
                if (!decode_link_target(target_hex, target, sizeof(target)) ||
                    !safe_link_target(relative, target)) {
                    refuse(error, error_size,
                           "the symlink on manifest line %lu has an unsafe "
                           "target",
                           line_number);
                    goto done;
                }
            } else if (type == 'm') {
                char key[32], value[4096];
                if (sscanf(line, "m %31s %4095[^\n]", key, value) != 2 ||
                    value[0] == '\0') {
                    refuse(error, error_size,
                           "manifest line %lu is not a valid metadata line",
                           line_number);
                    goto done;
                }
                continue;
            } else {
                refuse(error, error_size,
                       "manifest line %lu has an unknown entry type",
                       line_number);
                goto done;
            }
            if ((have_previous && strcmp(previous, relative) >= 0) ||
                !cbs_validate_stage_path(relative,
                                         &(CbsStagePolicy){1, 1, 1})) {
                refuse(error, error_size,
                       "the path on manifest line %lu is unsafe or out of "
                       "order",
                       line_number);
                goto done;
            }
            strcpy(previous, relative);
            have_previous = 1;
        }
        if (ferror(file)) {
            refuse(error, error_size, "the manifest could not be read");
            goto done;
        }
        if (offset != (size_t)payload_size) {
            refuse(error, error_size,
                   "the manifest accounts for %llu of the %llu payload bytes",
                   (unsigned long long)offset,
                   (unsigned long long)payload_size);
            goto done;
        }
    }
    result = 1;
done:
    if (file != NULL)
        fclose(file);
    free(data);
    free(manifest);
    free(payload);
    return result;
}

/* Verify the entire artifact before exposing identity or manifest entries. */
int cbs_cixpkg_verify_tree(const char *package_path, char *identity,
                           size_t identity_size) {
    return cbs_cixpkg_verify_tree_error(package_path, identity, identity_size,
                                        NULL, 0);
}

int cbs_cixpkg_read_license(const char *package_path, char *license,
                            size_t license_size) {
    unsigned char *data = NULL, *manifest = NULL;
    size_t total, manifest_size, frame, written;
    char digest[65], line[8192], key[32], value[4096];
    FILE *file;

    if (license == NULL || license_size == 0 ||
        !read_blob(package_path, &data, &total) || total < 352 ||
        memcmp(data, CIXPKG_MAGIC, 8) != 0 || get64(data + 8) != 352 ||
        get64(data + 16) > 1024ULL * 1024ULL * 1024ULL) {
        free(data);
        return 0;
    }
    manifest_size = (size_t)get64(data + 16);
    frame = ZSTD_findFrameCompressedSize(data + 352, total - 352);
    manifest = malloc(manifest_size + 1);
    if (ZSTD_isError(frame) || frame > total - 352 || manifest == NULL ||
        ZSTD_isError(written = ZSTD_decompress(manifest, manifest_size,
                                                data + 352, frame)) ||
        written != manifest_size ||
        !cbs_digest_text((char *)manifest, written, digest) ||
        memcmp(data + 32, digest, 64) != 0) {
        free(manifest);
        free(data);
        return 0;
    }
    file = fmemopen(manifest, manifest_size, "rb");
    if (file == NULL) {
        free(manifest);
        free(data);
        return 0;
    }
    while (fgets(line, sizeof(line), file) != NULL) {
        if (sscanf(line, "m %31s %4095[^\n]", key, value) == 2 &&
            strcmp(key, "license") == 0) {
            snprintf(license, license_size, "%s", value);
            fclose(file);
            free(manifest);
            free(data);
            return 1;
        }
    }
    fclose(file);
    free(manifest);
    free(data);
    license[0] = '\0';
    return 1;
}

typedef struct {
    char type;
    unsigned mode;
    unsigned long long size;
    char path[4096];
    char digest[65];
    char target[4096];
} CbsListEntry;

typedef struct {
    char key[64];
    char value[4096];
} CbsListMetadata;

typedef struct {
    CbsListEntry *entries;
    size_t count;
    size_t capacity;
    CbsListMetadata *metadata;
    size_t metadata_count;
    size_t metadata_capacity;
    char manifest_digest[65];
    char identity[65];
} CbsList;

/* Return the already verified canonical manifest for inspection commands.
 * Artifact framing, compression bounds, payload digest, and manifest entry
 * validation remain owned by cbs_cixpkg_verify_tree(); list and diff only
 * decode this shared result into their presentation model. */
static int cbs_read_verified_manifest(const char *path, CbsList *list,
                                      unsigned char **manifest_out,
                                      size_t *manifest_size_out) {
    unsigned char *data = NULL, *manifest = NULL;
    size_t total, manifest_size, frame, written;
    char digest[65];
    if (path == NULL || list == NULL || manifest_out == NULL ||
        manifest_size_out == NULL ||
        !cbs_cixpkg_verify_tree(path, list->identity, sizeof(list->identity)) ||
        !read_blob(path, &data, &total) || total < 352 ||
        memcmp(data, CIXPKG_MAGIC, 8) != 0 || get64(data + 8) != 352 ||
        (manifest_size = (size_t)get64(data + 16)) >
            1024ULL * 1024ULL * 1024ULL)
        goto failure;
    frame = ZSTD_findFrameCompressedSize(data + 352, total - 352);
    manifest = malloc(manifest_size + 1);
    if (ZSTD_isError(frame) || frame > total - 352 || manifest == NULL ||
        ZSTD_isError(written = ZSTD_decompress(manifest, manifest_size,
                                                data + 352, frame)) ||
        written != manifest_size ||
        !cbs_digest_text((char *)manifest, written, digest) ||
        memcmp(data + 32, digest, 64) != 0)
        goto failure;
    memcpy(list->manifest_digest, digest, sizeof(list->manifest_digest));
    free(data);
    *manifest_out = manifest;
    *manifest_size_out = manifest_size;
    return 1;
failure:
    free(data);
    free(manifest);
    return 0;
}

static void list_json_string(FILE *stream, const char *value) {
    const unsigned char *cursor = (const unsigned char *)(value == NULL ? "" : value);
    fputc('"', stream);
    while (*cursor != '\0') {
        if (*cursor == '"' || *cursor == '\\')
            fputc('\\', stream);
        if (*cursor == '\n')
            fputs("\\n", stream);
        else if (*cursor == '\r')
            fputs("\\r", stream);
        else if (*cursor == '\t')
            fputs("\\t", stream);
        else if (*cursor >= 0x20)
            fputc(*cursor, stream);
        ++cursor;
    }
    fputc('"', stream);
}

static void cbs_list_destroy(CbsList *list) {
    free(list->entries);
    free(list->metadata);
    memset(list, 0, sizeof(*list));
}

static int cbs_list_add_metadata(CbsList *list, const char *key,
                                 const char *value) {
    CbsListMetadata *grown;
    if (list->metadata_count == list->metadata_capacity) {
        size_t next = list->metadata_capacity == 0 ? 16 : list->metadata_capacity * 2;
        grown = realloc(list->metadata, next * sizeof(*grown));
        if (grown == NULL)
            return 0;
        list->metadata = grown;
        list->metadata_capacity = next;
    }
    if (snprintf(list->metadata[list->metadata_count].key, 64, "%s", key) >= 64 ||
        snprintf(list->metadata[list->metadata_count].value, 4096, "%s", value) >= 4096)
        return 0;
    ++list->metadata_count;
    return 1;
}

static int cbs_list_metadata_equal(const CbsList *left, const CbsList *right) {
    size_t index, match;
    if (left->metadata_count != right->metadata_count)
        return 0;
    for (index = 0; index < left->metadata_count; ++index) {
        match = 0;
        for (size_t other = 0; other < right->metadata_count; ++other)
            if (strcmp(left->metadata[index].key, right->metadata[other].key) == 0 &&
                strcmp(left->metadata[index].value, right->metadata[other].value) == 0) {
                match = 1;
                break;
            }
        if (!match)
            return 0;
    }
    return 1;
}

static int cbs_list_add(CbsList *list, const CbsListEntry *entry) {
    if (list->count == list->capacity) {
        size_t next = list->capacity == 0 ? 32 : list->capacity * 2;
        CbsListEntry *grown = realloc(list->entries, next * sizeof(*grown));
        if (grown == NULL)
            return 0;
        list->entries = grown;
        list->capacity = next;
    }
    list->entries[list->count++] = *entry;
    return 1;
}

static int cbs_list_load(const char *path, CbsList *list) {
    unsigned char *manifest = NULL;
    size_t manifest_size;
    char line[8192], type, mode_text[32], entry_digest[65], relative[4096];
    FILE *file = NULL;
    char target_hex[8192];
    unsigned uid, gid;
    unsigned long long entry_size;
    if (list == NULL ||
        !cbs_read_verified_manifest(path, list, &manifest, &manifest_size))
        goto failure;
    file = fmemopen(manifest, manifest_size, "rb");
    if (file == NULL)
        goto failure;
    while (fgets(line, sizeof(line), file) != NULL) {
        CbsListEntry entry;
        memset(&entry, 0, sizeof(entry));
        if (sscanf(line, "%c", &type) != 1)
            goto failure;
        if (type == 'm') {
            if (sscanf(line, "m %31s %4095[^\n]", mode_text, relative) != 2 ||
                !cbs_list_add_metadata(list, mode_text, relative))
                goto failure;
            continue;
        }
        if (type == 'f') {
            if (sscanf(line, "f %31s %u %u %llu %64s %4095[^\n]",
                       mode_text, &uid, &gid, &entry_size, entry_digest,
                       relative) != 6 || !parse_mode(mode_text, &entry.mode) ||
                uid != 0 || gid != 0)
                goto failure;
            entry.type = 'f';
            entry.size = entry_size;
            snprintf(entry.digest, sizeof(entry.digest), "%s", entry_digest);
        } else if (type == 'd') {
            if (sscanf(line, "d %31s %u %u %4095[^\n]", mode_text, &uid,
                       &gid, relative) != 4 || !parse_mode(mode_text, &entry.mode) ||
                uid != 0 || gid != 0)
                goto failure;
            entry.type = 'd';
        } else if (type == 'l') {
            if (sscanf(line, "l %31s %u %u %8191s %4095[^\n]", mode_text,
                       &uid, &gid, target_hex, relative) != 5 ||
                !parse_mode(mode_text, &entry.mode) || uid != 0 || gid != 0 ||
                !decode_link_target(target_hex, entry.target,
                                    sizeof(entry.target)))
                goto failure;
            entry.type = 'l';
        } else
            goto failure;
        if (!cbs_validate_stage_path(relative, &(CbsStagePolicy){1, 1, 1}))
            goto failure;
        snprintf(entry.path, sizeof(entry.path), "%s", relative);
        if (!cbs_list_add(list, &entry))
            goto failure;
    }
    if (ferror(file))
        goto failure;
    fclose(file);
    free(manifest);
    return 1;
failure:
    if (file != NULL)
        fclose(file);
    free(manifest);
    cbs_list_destroy(list);
    return 0;
}

static int cbs_list_matches(const CbsListEntry *entry, const char *prefix,
                            char type) {
    return entry != NULL &&
           (prefix == NULL || strncmp(entry->path, prefix, strlen(prefix)) == 0) &&
           (type == '\0' || entry->type == type);
}

static void cbs_list_filter(CbsList *list, const char *prefix, char type) {
    size_t read, write = 0;
    if (prefix == NULL && type == '\0')
        return;
    for (read = 0; read < list->count; ++read)
        if (cbs_list_matches(&list->entries[read], prefix, type))
            list->entries[write++] = list->entries[read];
    list->count = write;
}

int cbs_cixpkg_list(const char *package_path, FILE *stream, int json) {
    return cbs_cixpkg_list_filtered(package_path, stream, json, NULL, '\0');
}

int cbs_cixpkg_list_filtered(const char *package_path, FILE *stream, int json,
                             const char *prefix, char type) {
    CbsList list = {0};
    size_t index;
    if (stream == NULL || !cbs_list_load(package_path, &list))
        return 0;
    cbs_list_filter(&list, prefix, type);
    if (json) {
        fputs("{\"schema\":\"cbs.cixpkg-list/v2\",\"identity\":", stream);
        list_json_string(stream, list.identity);
        fputs(",\"manifest_digest\":", stream);
        list_json_string(stream, list.manifest_digest);
        fputs(",\"metadata\":[", stream);
        for (index = 0; index < list.metadata_count; ++index) {
            if (index != 0)
                fputc(',', stream);
            fputs("{\"key\":", stream);
            list_json_string(stream, list.metadata[index].key);
            fputs(",\"value\":", stream);
            list_json_string(stream, list.metadata[index].value);
            fputc('}', stream);
        }
        fputs("],\"entries\":[", stream);
        for (index = 0; index < list.count; ++index) {
            CbsListEntry *entry = &list.entries[index];
            if (index != 0)
                fputc(',', stream);
            fprintf(stream, "{\"type\":\"%c\",\"mode\":%u,\"size\":%llu,\"path\":",
                    entry->type, entry->mode, entry->size);
            list_json_string(stream, entry->path);
            fputs(",\"digest\":", stream);
            list_json_string(stream, entry->digest);
            fputs(",\"target\":", stream);
            list_json_string(stream, entry->target);
            fputc('}', stream);
        }
        fputs("]}\n", stream);
    } else {
        fprintf(stream, "identity %s\nmanifest-digest %s\n", list.identity,
                list.manifest_digest);
        for (index = 0; index < list.metadata_count; ++index)
            fprintf(stream, "metadata %s %s\n", list.metadata[index].key,
                    list.metadata[index].value);
        for (index = 0; index < list.count; ++index)
            fprintf(stream, "%c %04o %llu %s %s%s%s\n", list.entries[index].type,
                    list.entries[index].mode, list.entries[index].size,
                    list.entries[index].digest, list.entries[index].path,
                    list.entries[index].type == 'l' ? " -> " : "",
                    list.entries[index].type == 'l' ? list.entries[index].target : "");
    }
    cbs_list_destroy(&list);
    return fflush(stream) == 0;
}

int cbs_cixpkg_diff(const char *left, const char *right, FILE *stream,
                    int json, int *different) {
    return cbs_cixpkg_diff_filtered(left, right, stream, json, different,
                                    NULL, '\0');
}

int cbs_cixpkg_diff_filtered(const char *left, const char *right, FILE *stream,
                             int json, int *different, const char *prefix,
                             char type) {
    CbsList a = {0}, b = {0};
    size_t ai = 0, bi = 0;
    int differs = 0;
    int first = 1;
    size_t added = 0, removed = 0, changed = 0;
    unsigned long long changed_bytes = 0;
    if (different != NULL)
        *different = 0;
    if (stream == NULL || !cbs_list_load(left, &a) || !cbs_list_load(right, &b))
        goto failure;
    cbs_list_filter(&a, prefix, type);
    cbs_list_filter(&b, prefix, type);
    if (json)
        fputs("{\"schema\":\"cbs.cixpkg-diff/v1\",\"changes\":[", stream);
    while (ai < a.count || bi < b.count) {
        const CbsListEntry *entry = NULL;
        char kind;
        int same = 0;
        if (bi == b.count ||
            (ai < a.count && strcmp(a.entries[ai].path, b.entries[bi].path) < 0)) {
            kind = '-';
            entry = &a.entries[ai++];
            ++removed;
        } else if (ai == a.count ||
                   strcmp(a.entries[ai].path, b.entries[bi].path) > 0) {
            kind = '+';
            entry = &b.entries[bi++];
            ++added;
        } else {
            entry = &a.entries[ai++];
            same = entry->type == b.entries[bi].type &&
                   entry->mode == b.entries[bi].mode && entry->size == b.entries[bi].size &&
                   strcmp(entry->digest, b.entries[bi].digest) == 0 &&
                   strcmp(entry->target, b.entries[bi].target) == 0;
            ++bi;
            if (same)
                continue;
            kind = '~';
            ++changed;
            changed_bytes += entry->size > b.entries[bi - 1].size
                                 ? entry->size - b.entries[bi - 1].size
                                 : b.entries[bi - 1].size - entry->size;
        }
        differs = 1;
        if (json) {
            if (!first)
                fputc(',', stream);
            first = 0;
            fprintf(stream, "{\"change\":\"%c\",\"path\":", kind);
            list_json_string(stream, entry->path);
            if (kind == '~') {
                const CbsListEntry *other = &b.entries[bi - 1];
                int field_first = 1;
                fputs(",\"fields\":[", stream);
                if (entry->type != other->type) {
                    fputs("\"type\"", stream); field_first = 0;
                }
                if (entry->mode != other->mode) {
                    if (!field_first) fputc(',', stream);
                    fputs("\"mode\"", stream); field_first = 0;
                }
                if (entry->size != other->size) {
                    if (!field_first) fputc(',', stream);
                    fputs("\"size\"", stream); field_first = 0;
                }
                if (strcmp(entry->digest, other->digest) != 0) {
                    if (!field_first) fputc(',', stream);
                    fputs("\"digest\"", stream); field_first = 0;
                }
                if (strcmp(entry->target, other->target) != 0) {
                    if (!field_first) fputc(',', stream);
                    fputs("\"target\"", stream);
                }
                fputc(']', stream);
            }
            fputc('}', stream);
        } else {
            if (kind == '~') {
                const CbsListEntry *other = &b.entries[bi - 1];
                fprintf(stream, "~ %s [", entry->path);
                if (entry->type != other->type) fputs("type,", stream);
                if (entry->mode != other->mode) fputs("mode,", stream);
                if (entry->size != other->size) fputs("size,", stream);
                if (strcmp(entry->digest, other->digest) != 0) fputs("digest,", stream);
                if (strcmp(entry->target, other->target) != 0) fputs("target", stream);
                fputs("]\n", stream);
            } else
                fprintf(stream, "%c %s\n", kind, entry->path);
        }
    }
    if (!cbs_list_metadata_equal(&a, &b)) {
        differs = 1;
        if (json) {
            if (!first)
                fputc(',', stream);
            first = 0;
            fputs("{\"change\":\"~\",\"path\":\"<metadata>\"}", stream);
        } else
            fputs("~ <metadata>\n", stream);
    }
    if (json)
        fprintf(stream, "],\"summary\":{\"added\":%zu,\"removed\":%zu,\"changed\":%zu,\"changed_bytes\":%llu}}\n",
                added, removed, changed, changed_bytes);
    cbs_list_destroy(&a);
    cbs_list_destroy(&b);
    if (different != NULL)
        *different = differs;
    return fflush(stream) == 0;
failure:
    cbs_list_destroy(&a);
    cbs_list_destroy(&b);
    return 0;
}

/* Remove a temporary extraction tree recursively. */
static int remove_tree(const char *path) {
    DIR *directory = opendir(path);
    struct dirent *entry;
    char child[4096];
    if (directory == NULL)
        return unlink(path) == 0 || errno == ENOENT;
    while ((entry = readdir(directory)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        if (snprintf(child, sizeof(child), "%s/%s", path, entry->d_name) >=
                (int)sizeof(child) ||
            !remove_tree(child)) {
            closedir(directory);
            return 0;
        }
    }
    closedir(directory);
    return rmdir(path) == 0 || errno == ENOENT;
}

/* Create parent directories for one manifest entry. */
static int make_parent_dirs(const char *root, const char *relative) {
    char path[4096], *cursor;
    if (snprintf(path, sizeof(path), "%s/%s", root, relative) >=
        (int)sizeof(path))
        return 0;
    cursor = strrchr(path, '/');
    if (cursor == NULL)
        return 1;
    *cursor = '\0';
    for (cursor = path + strlen(root) + 1; *cursor != '\0'; ++cursor) {
        if (*cursor != '/')
            continue;
        *cursor = '\0';
        if (mkdir(path, 0700) != 0 && errno != EEXIST)
            return 0;
        *cursor = '/';
    }
    return mkdir(path, 0700) == 0 || errno == EEXIST;
}

/* Verify, populate, and atomically publish one extracted package tree. */
int cbs_cixpkg_extract(const char *package_path, const char *destination) {
    unsigned char *data = NULL, *manifest = NULL, *payload = NULL;
    size_t total, manifest_frame, manifest_compressed, payload_compressed;
    size_t manifest_size, payload_size, written, offset = 0;
    uint64_t manifest_length, payload_length;
    char temporary[4096] = {0}, line[8192], type, mode_text[32], digest[65],
         relative[4096];
    unsigned long long entry_size;
    FILE *file = NULL;
    int descriptor = -1, ok = 0;
    if (!package_path || !destination || strlen(destination) == 0 ||
        strlen(destination) > sizeof(temporary) - 32 ||
        access(destination, F_OK) == 0 ||
        !read_blob(package_path, &data, &total) || total < 352 ||
        memcmp(data, CIXPKG_MAGIC, 8) != 0 || get64(data + 8) != 352 ||
        (manifest_length = get64(data + 16)) > 1024ULL * 1024ULL * 1024ULL ||
        (payload_length = get64(data + 24)) > 1024ULL * 1024ULL * 1024ULL)
        goto cleanup;
    manifest_size = (size_t)manifest_length;
    payload_size = (size_t)payload_length;
    manifest_frame = ZSTD_findFrameCompressedSize(data + 352, total - 352);
    if (ZSTD_isError(manifest_frame) || manifest_frame > total - 352)
        goto cleanup;
    manifest_compressed = manifest_frame;
    payload_compressed = total - 352 - manifest_compressed;
    manifest = malloc(manifest_size + 1);
    payload = malloc(payload_size == 0 ? 1 : payload_size);
    if (!manifest || !payload)
        goto cleanup;
    written = ZSTD_decompress(manifest, manifest_size, data + 352,
                              manifest_compressed);
    if (ZSTD_isError(written) || written != manifest_size ||
        !cbs_digest_text((char *)manifest, written, digest) ||
        memcmp(data + 32, digest, 64) != 0)
        goto cleanup;
    written =
        ZSTD_decompress(payload, payload_size, data + 352 + manifest_compressed,
                        payload_compressed);
    if (ZSTD_isError(written) || written != payload_size ||
        !cbs_digest_text((char *)payload, written, digest) ||
        memcmp(data + 96, digest, 64) != 0)
        goto cleanup;
    if (snprintf(temporary, sizeof(temporary), "%s.cbs-tmp-XXXXXX",
                 destination) >= (int)sizeof(temporary))
        goto cleanup;
    descriptor = mkstemp(temporary);
    if (descriptor < 0 || close(descriptor) != 0 || unlink(temporary) != 0 ||
        mkdir(temporary, 0700) != 0)
        goto cleanup;
    file = fmemopen(manifest, manifest_size, "rb");
    if (!file)
        goto cleanup;
    {
        char previous[4096] = {0};
        int have_previous = 0;
        while (fgets(line, sizeof(line), file) != NULL) {
            char path[4096], entry_digest[65];
            unsigned mode;
            int output;
            if (sscanf(line, "%c", &type) != 1)
                goto cleanup;
            if (type == 'f') {
                unsigned uid, gid;
                int parsed =
                    sscanf(line, "f %31s %u %u %llu %64s %4095[^\n]", mode_text,
                           &uid, &gid, &entry_size, entry_digest, relative);
                if (parsed != 6 || !parse_mode(mode_text, &mode) || uid != 0 ||
                    gid != 0 || entry_size > payload_size ||
                    entry_size > payload_size - offset ||
                    !cbs_digest_text((char *)payload + offset,
                                     (size_t)entry_size, digest) ||
                    strcmp(digest, entry_digest) != 0 ||
                    snprintf(path, sizeof(path), "%s/%s", temporary,
                             relative) >= (int)sizeof(path) ||
                    !make_parent_dirs(temporary, relative))
                    goto cleanup;
            } else if (type == 'd') {
                unsigned uid, gid;
                if (sscanf(line, "d %31s %u %u %4095[^\n]", mode_text, &uid,
                           &gid, relative) != 4 ||
                    !parse_mode(mode_text, &mode) || uid != 0 || gid != 0 ||
                    snprintf(path, sizeof(path), "%s/%s", temporary,
                             relative) >= (int)sizeof(path) ||
                    !cbs_validate_stage_path(relative,
                                             &(CbsStagePolicy){1, 1, 1}) ||
                    !make_parent_dirs(temporary, relative))
                    goto cleanup;
                if (mkdir(path, mode & 07777) != 0 && errno != EEXIST)
                    goto cleanup;
                offset += 0;
                if (have_previous && strcmp(previous, relative) >= 0)
                    goto cleanup;
                strcpy(previous, relative);
                have_previous = 1;
                continue;
            } else if (type == 'l') {
                char target_hex[8192], target[4096];
                unsigned uid, gid;
                if (sscanf(line, "l %31s %u %u %8191s %4095[^\n]", mode_text,
                           &uid, &gid, target_hex, relative) != 5 ||
                    !parse_mode(mode_text, &mode) || uid != 0 || gid != 0 ||
                    !decode_link_target(target_hex, target, sizeof(target)) ||
                    !cbs_validate_stage_path(relative,
                                             &(CbsStagePolicy){1, 1, 1}) ||
                    snprintf(path, sizeof(path), "%s/%s", temporary,
                             relative) >= (int)sizeof(path) ||
                    !make_parent_dirs(temporary, relative))
                    goto cleanup;
                if (!safe_link_target(relative, target))
                    goto cleanup;
                if (symlink(target, path) != 0)
                    goto cleanup;
                if (have_previous && strcmp(previous, relative) >= 0)
                    goto cleanup;
                strcpy(previous, relative);
                have_previous = 1;
                continue;
            } else if (type == 'm') {
                char key[32], value[4096];
                if (sscanf(line, "m %31s %4095[^\n]", key, value) != 2 ||
                    value[0] == '\0')
                    goto cleanup;
                continue;
            } else
                goto cleanup;
            if (have_previous && strcmp(previous, relative) >= 0 ||
                !cbs_validate_stage_path(relative, &(CbsStagePolicy){1, 1, 1}))
                goto cleanup;
            strcpy(previous, relative);
            have_previous = 1;
            output = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW,
                          mode & 07777);
            if (output < 0 ||
                write(output, payload + offset, (size_t)entry_size) !=
                    (ssize_t)entry_size ||
                fchmod(output, mode & 07777) != 0 || close(output) != 0) {
                if (output >= 0)
                    close(output);
                goto cleanup;
            }
            offset += (size_t)entry_size;
        }
    }
    if (ferror(file) || offset != payload_size)
        goto cleanup;
    fclose(file);
    file = NULL;
    if (rename(temporary, destination) != 0)
        goto cleanup;
    ok = 1;
cleanup:
    if (file)
        fclose(file);
    if (descriptor >= 0)
        close(descriptor);
    if (!ok && temporary[0] != '\0')
        remove_tree(temporary);
    free(data);
    free(manifest);
    free(payload);
    return ok;
}
