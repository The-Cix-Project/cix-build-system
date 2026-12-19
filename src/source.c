/* SHA-256 verification, cache binding, and source preparation. */
#include "cbs.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    /* Eight 32-bit working words of the SHA-256 digest state. */
    uint32_t state[8];
    /* Number of input bits processed so far. */
    uint64_t bits;
    /* Current 512-bit compression block. */
    unsigned char block[64];
    /* Number of bytes currently stored in block. */
    size_t used;
} Sha256;

/* Fingerprints repeatedly inspect the same verified toolchain files while a
 * process packages several outputs.  Reuse a digest only while the file's
 * identity and metadata are unchanged; ctime is included so same-size files
 * whose contents are replaced without an mtime change cannot stay cached. */
typedef struct {
    char *path;
    dev_t device;
    ino_t inode;
    off_t size;
    time_t mtime;
    long mtime_nsec;
    time_t ctime;
    long ctime_nsec;
    char digest[65];
} DigestCacheEntry;

#define CBS_DIGEST_CACHE_CAPACITY 4096
static DigestCacheEntry digest_cache[CBS_DIGEST_CACHE_CAPACITY];
static size_t digest_cache_count;

static int digest_cache_stat_matches(const DigestCacheEntry *entry,
                                     const struct stat *status) {
    return entry->device == status->st_dev && entry->inode == status->st_ino &&
           entry->size == status->st_size && entry->mtime == status->st_mtime &&
           entry->mtime_nsec == status->st_mtim.tv_nsec &&
           entry->ctime == status->st_ctime &&
           entry->ctime_nsec == status->st_ctim.tv_nsec;
}

/* Rotate a SHA-256 working word to the right. */
static uint32_t rotate_right(uint32_t value, unsigned count) {
    return (value >> count) | (value << (32U - count));
}

/* Compress one 512-bit block into the SHA-256 state. */
static void transform(Sha256 *sha, const unsigned char block[64]) {
    static const uint32_t k[64] = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU,
        0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U,
        0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U,
        0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
        0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U,
        0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
        0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
        0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U,
        0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U, 0x1e376c08U,
        0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU,
        0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};
    uint32_t w[64], a, b, c, d, e, f, g, h;
    size_t i;
    for (i = 0; i < 16; ++i)
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | block[i * 4 + 3];
    for (; i < 64; ++i) {
        uint32_t x = rotate_right(w[i - 15], 7) ^ rotate_right(w[i - 15], 18) ^
                     (w[i - 15] >> 3);
        uint32_t y = rotate_right(w[i - 2], 17) ^ rotate_right(w[i - 2], 19) ^
                     (w[i - 2] >> 10);
        w[i] = w[i - 16] + x + w[i - 7] + y;
    }
    a = sha->state[0];
    b = sha->state[1];
    c = sha->state[2];
    d = sha->state[3];
    e = sha->state[4];
    f = sha->state[5];
    g = sha->state[6];
    h = sha->state[7];
    for (i = 0; i < 64; ++i) {
        uint32_t s1 =
            rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        uint32_t t1 = h + s1 + ((e & f) ^ ((~e) & g)) + k[i] + w[i];
        uint32_t s0 =
            rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        uint32_t t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    sha->state[0] += a;
    sha->state[1] += b;
    sha->state[2] += c;
    sha->state[3] += d;
    sha->state[4] += e;
    sha->state[5] += f;
    sha->state[6] += g;
    sha->state[7] += h;
}

/* Initialize a SHA-256 context with the standard initial state. */
static void initialize(Sha256 *sha) {
    static const uint32_t state[8] = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U,
                                      0xa54ff53aU, 0x510e527fU, 0x9b05688cU,
                                      0x1f83d9abU, 0x5be0cd19U};
    memset(sha, 0, sizeof(*sha));
    memcpy(sha->state, state, sizeof(state));
}

/* Add arbitrary input bytes to a SHA-256 context. */
static void update(Sha256 *sha, const unsigned char *data, size_t length) {
    while (length) {
        size_t room = 64 - sha->used;
        size_t take = length < room ? length : room;
        memcpy(sha->block + sha->used, data, take);
        sha->used += take;
        data += take;
        length -= take;
        sha->bits += (uint64_t)take * 8U;
        if (sha->used == 64) {
            transform(sha, sha->block);
            sha->used = 0;
        }
    }
}

/* Pad and finish a SHA-256 calculation. */
static void finish(Sha256 *sha, unsigned char digest[32]) {
    size_t i;
    sha->block[sha->used++] = 0x80;
    if (sha->used > 56) {
        while (sha->used < 64)
            sha->block[sha->used++] = 0;
        transform(sha, sha->block);
        sha->used = 0;
    }
    while (sha->used < 56)
        sha->block[sha->used++] = 0;
    for (i = 0; i < 8; ++i)
        sha->block[56 + i] = (unsigned char)(sha->bits >> (56 - 8 * i));
    transform(sha, sha->block);
    for (i = 0; i < 32; ++i)
        digest[i] = (unsigned char)(sha->state[i / 4] >> (24 - 8 * (i % 4)));
}

/* Hash a file and return its lowercase hexadecimal SHA-256 digest. */
int cbs_digest_file(const char *path, char output[65]) {
    static const char hex[] = "0123456789abcdef";
    unsigned char buffer[32768], digest[32];
    Sha256 sha;
    struct stat status;
    size_t index;
    FILE *file = fopen(path, "rb");
    size_t length, i;
    if (file == NULL || fstat(fileno(file), &status) != 0) {
        if (file != NULL)
            fclose(file);
        return 0;
    }
    for (index = 0; index < digest_cache_count; ++index)
        if (strcmp(digest_cache[index].path, path) == 0 &&
            digest_cache_stat_matches(&digest_cache[index], &status)) {
            memcpy(output, digest_cache[index].digest, sizeof(digest_cache[index].digest));
            fclose(file);
            return 1;
        }
    initialize(&sha);
    while ((length = fread(buffer, 1, sizeof(buffer), file)) > 0)
        update(&sha, buffer, length);
    if (ferror(file) || fclose(file) != 0)
        return 0;
    finish(&sha, digest);
    for (i = 0; i < 32; ++i) {
        output[i * 2] = hex[digest[i] >> 4];
        output[i * 2 + 1] = hex[digest[i] & 15];
    }
    output[64] = '\0';
    if (digest_cache_count < CBS_DIGEST_CACHE_CAPACITY) {
        DigestCacheEntry *entry = &digest_cache[digest_cache_count++];
        entry->path = cbs_duplicate(path);
        entry->device = status.st_dev;
        entry->inode = status.st_ino;
        entry->size = status.st_size;
        entry->mtime = status.st_mtime;
        entry->mtime_nsec = status.st_mtim.tv_nsec;
        entry->ctime = status.st_ctime;
        entry->ctime_nsec = status.st_ctim.tv_nsec;
        memcpy(entry->digest, output, sizeof(entry->digest));
    }
    return 1;
}

/* Hash an in-memory byte string and return its hexadecimal digest. */
int cbs_digest_text(const char *text, size_t length, char output[65]) {
    Sha256 sha;
    unsigned char digest[32];
    size_t i;
    static const char hex[] = "0123456789abcdef";
    if (text == NULL || output == NULL)
        return 0;
    initialize(&sha);
    update(&sha, (const unsigned char *)text, length);
    finish(&sha, digest);
    for (i = 0; i < 32; ++i) {
        output[i * 2] = hex[digest[i] >> 4];
        output[i * 2 + 1] = hex[digest[i] & 15];
    }
    output[64] = '\0';
    return 1;
}

/* Convert source declarations in the AST into fetchable source records. */
int cbs_sources_from_document(const CbsNode *document, CbsSourceSet *set) {
    const CbsNode *package, *block = NULL;
    size_t i, j;
    memset(set, 0, sizeof(*set));
    if (document == NULL || document->child_count != 1)
        return 0;
    package = document->children[0];
    for (i = 0; i < package->child_count; ++i)
        if (package->children[i]->kind == CBS_NODE_SOURCES)
            block = package->children[i];
    if (block == NULL)
        return 1;
    set->items = cbs_allocate(block->child_count * sizeof(*set->items));
    set->count = block->child_count;
    for (i = 0; i < set->count; ++i) {
        const CbsNode *node = block->children[i];
        CbsSource *source = &set->items[i];
        source->kind = node->name;
        source->name = node->value;
        source->url_count = node->child_count - 1;
        source->urls = cbs_allocate(source->url_count * sizeof(*source->urls));
        for (j = 0; j < source->url_count; ++j)
            source->urls[j] = node->children[j]->value;
        source->sha256 = node->children[node->child_count - 1]->value;
    }
    return 1;
}

/* Release source URLs, names, and verification paths. */
void cbs_source_set_destroy(CbsSourceSet *set) {
    size_t i;
    for (i = 0; i < set->count; ++i) {
        free(set->items[i].urls);
        free(set->items[i].verified_path);
    }
    free(set->bindings);
    free(set->items);
    memset(set, 0, sizeof(*set));
}

/* Verify one downloaded source against its declared digest. */
int cbs_source_verify(CbsSource *source, const char *path,
                      const char *recipe_path, const char *recipe_source,
                      CbsLocation location) {
    char actual[65], message[512];
    free(source->verified_path);
    source->verified_path = NULL;
    if (!cbs_digest_file(path, actual)) {
        snprintf(message, sizeof(message),
                 "source `%s` could not be hashed; errno=%d", source->name,
                 errno);
        cbs_diagnostic(recipe_path, recipe_source, location, "error",
                       "CPDL-E5001", CBS_DIAG_SOURCE, message);
        return 0;
    }
    if (strcmp(actual, source->sha256) != 0) {
        snprintf(message, sizeof(message),
                 "source `%s` checksum mismatch; expected %s; computed %s",
                 source->name, source->sha256, actual);
        cbs_diagnostic(recipe_path, recipe_source, location, "error",
                       "CPDL-E5001", CBS_DIAG_SOURCE, message);
        return 0;
    }
    source->verified_path = cbs_duplicate(path);
    return 1;
}

/* Bind verified source paths to the execution context. */
int cbs_sources_apply_execution_context(CbsSourceSet *set,
                                        CbsExecutionContext *context) {
    size_t i;
    for (i = 0; i < set->count; ++i)
        if (set->items[i].verified_path == NULL)
            return 0;
    free(set->bindings);
    set->bindings = cbs_allocate(set->count * sizeof(*set->bindings));
    for (i = 0; i < set->count; ++i) {
        set->bindings[i].name = set->items[i].name;
        set->bindings[i].path = set->items[i].verified_path;
    }
    context->sources = set->bindings;
    context->source_count = set->count;
    return 1;
}

/* Resolve all sources from cache or through the supplied fetch service. */
static int sources_fetch_events(
    CbsSourceSet *set, const char *cache_directory,
    const CbsFetchService *service, const char *recipe_path,
    const char *recipe_source, CbsLocation location,
    const CbsExecutionContext *context) {
    CbsExecutionContext *mutable_context = (CbsExecutionContext *)context;
    size_t source_index, url_index;
    char cache_path[4096], temporary_path[4096], error[256], message[768];
    const char *last_url = "none";
    int descriptor;
    struct timespec started, finished;

    if (cache_directory == NULL)
        return 0;
    for (source_index = 0; source_index < set->count; ++source_index) {
        CbsSource *source = &set->items[source_index];
        int verified = 0;
        if (mutable_context != NULL) {
            mutable_context->current_source_bytes = 0;
            mutable_context->current_fetch_duration_ms = 0;
        }
        if (snprintf(cache_path, sizeof(cache_path), "%s/%s", cache_directory,
                     source->sha256) >= (int)sizeof(cache_path))
            return 0;
        if (access(cache_path, R_OK) == 0 &&
            cbs_source_verify(source, cache_path, recipe_path, recipe_source,
                              location)) {
            struct stat cached;
            if (mutable_context != NULL && stat(cache_path, &cached) == 0)
                mutable_context->current_source_bytes =
                    (unsigned long long)cached.st_size;
            if (!cbs_emit_build_event(context, "source-cache-hit", NULL,
                                      source->name, source->sha256, 0, 0, 0,
                                      0))
                return 0;
            continue;
        }
        if (!cbs_emit_build_event(context, "source-cache-miss", NULL,
                                  source->name, source->sha256, 0, 0, 0, 0))
            return 0;
        unlink(cache_path);
        if (service == NULL || service->fetch == NULL) {
            snprintf(message, sizeof(message),
                     "source `%s` is not cached and networking is unavailable",
                     source->name);
            cbs_diagnostic(recipe_path, recipe_source, location, "error",
                           "CPDL-E5001", CBS_DIAG_SOURCE, message);
            return 0;
        }
        for (url_index = 0; url_index < source->url_count; ++url_index) {
            last_url = source->urls[url_index];
            if (snprintf(temporary_path, sizeof(temporary_path),
                         "%s/.cbs-fetch-XXXXXX",
                         cache_directory) >= (int)sizeof(temporary_path))
                return 0;
            descriptor = mkstemp(temporary_path);
            if (descriptor < 0)
                continue;
            close(descriptor);
            error[0] = '\0';
            clock_gettime(CLOCK_MONOTONIC, &started);
            if (service->fetch(source->urls[url_index], temporary_path,
                               service->user, error, sizeof(error)) &&
                cbs_source_verify(source, temporary_path, recipe_path,
                                  recipe_source, location) &&
                rename(temporary_path, cache_path) == 0) {
                free(source->verified_path);
                source->verified_path = cbs_duplicate(cache_path);
                verified = 1;
                clock_gettime(CLOCK_MONOTONIC, &finished);
                if (mutable_context != NULL) {
                    long long milliseconds =
                        (long long)(finished.tv_sec - started.tv_sec) * 1000LL +
                        (long long)(finished.tv_nsec - started.tv_nsec) /
                            1000000LL;
                    mutable_context->current_fetch_duration_ms =
                        milliseconds > 0 ? (unsigned long long)milliseconds : 0;
                }
                if (mutable_context != NULL) {
                    struct stat fetched;
                    if (stat(cache_path, &fetched) == 0)
                        mutable_context->current_source_bytes =
                            (unsigned long long)fetched.st_size;
                }
                if (!cbs_emit_build_event(
                        context, "source-fetched", NULL, source->name,
                        source->urls[url_index], 0, 0, 0, 0))
                    return 0;
                break;
            }
            unlink(temporary_path);
        }
        if (!verified) {
            snprintf(message, sizeof(message),
                     "source `%s` could not be fetched from `%s`; cause: %s",
                     source->name, last_url,
                     error[0] == '\0' ? "all mirrors failed" : error);
            cbs_diagnostic(recipe_path, recipe_source, location, "error",
                           "CPDL-E5001", CBS_DIAG_SOURCE, message);
            return 0;
        }
    }
    return 1;
}

int cbs_sources_fetch(CbsSourceSet *set, const char *cache_directory,
                      const CbsFetchService *service, const char *recipe_path,
                      const char *recipe_source, CbsLocation location) {
    return sources_fetch_events(set, cache_directory, service, recipe_path,
                                recipe_source, location, NULL);
}

int cbs_sources_verify_with_events(
    CbsSourceSet *set, const char *cache_directory,
    const CbsFetchService *service, const char *recipe_path,
    const char *recipe_source, CbsLocation location,
    const CbsExecutionContext *context) {
    return set != NULL && cache_directory != NULL &&
           sources_fetch_events(set, cache_directory, service, recipe_path,
                                recipe_source, location, context);
}

/* Derive a safe leaf name for a preserved non-archive source. */
static int source_leaf_name(const CbsSource *source, char output[4096]) {
    const char *url;
    const char *leaf;
    const char *end;
    size_t length;

    if (source == NULL || source->url_count == 0 || source->urls[0] == NULL)
        return 0;
    url = source->urls[0];
    leaf = strrchr(url, '/');
    leaf = leaf == NULL ? url : leaf + 1;
    end = strpbrk(leaf, "?#");
    length = end == NULL ? strlen(leaf) : (size_t)(end - leaf);
    if (length == 0 || length >= 4096 ||
        (length == 1 && leaf[0] == '.') ||
        (length == 2 && leaf[0] == '.' && leaf[1] == '.') ||
        memchr(leaf, '\\', length) != NULL)
        return 0;
    memcpy(output, leaf, length);
    output[length] = '\0';
    return 1;
}

/* Preserve a verified ordinary file beneath its main-source directory. */
static int preserve_source_file(const CbsSource *source,
                                const char *destination, const char *recipe,
                                const char *text, CbsLocation location) {
    char leaf[4096], path[4096];
    int input = -1, output = -1;
    unsigned char buffer[32768];
    ssize_t received;
    int ok = 0;

    if (!source_leaf_name(source, leaf) ||
        snprintf(path, sizeof(path), "%s/%s", destination, leaf) >=
            (int)sizeof(path))
        goto failure;
    input = open(source->verified_path, O_RDONLY | O_CLOEXEC);
    output = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (input < 0 || output < 0)
        goto failure;
    while ((received = read(input, buffer, sizeof(buffer))) > 0) {
        ssize_t offset = 0;
        while (offset < received) {
            ssize_t written = write(output, buffer + offset,
                                    (size_t)(received - offset));
            if (written < 0 && errno == EINTR)
                continue;
            if (written <= 0)
                goto failure;
            offset += written;
        }
    }
    if (received < 0 || close(output) != 0)
        goto failure;
    output = -1;
    ok = 1;
failure:
    if (input >= 0)
        close(input);
    if (output >= 0)
        close(output);
    if (!ok) {
        unlink(path);
        cbs_diagnostic(recipe, text, location, "error", "CPDL-E5001",
                       CBS_DIAG_SOURCE,
                       "cannot preserve non-archive source in the source tree");
    }
    return ok;
}

/* Fetch and extract all sources into the build source directory. */
int cbs_prepare_sources_with_events(
    CbsSourceSet *set, const char *cache_directory, const char *source_root,
    const CbsFetchService *service, const char *recipe_path,
    const char *recipe_source, CbsLocation location,
    const CbsExecutionContext *context) {
    size_t i;
    char destination[4096];
    if (set == NULL || cache_directory == NULL || source_root == NULL ||
        !sources_fetch_events(set, cache_directory, service, recipe_path,
                              recipe_source, location, context))
        return 0;
    for (i = 0; i < set->count; ++i) {
        CbsSource *source = &set->items[i];
        int archive_kind;
        if (source->verified_path == NULL || source->name == NULL ||
            source->kind == NULL || strcmp(source->kind, "main") != 0)
            continue;
        if (snprintf(destination, sizeof(destination), "%s/%s", source_root,
                     source->name) >= (int)sizeof(destination) ||
            (mkdir(destination, 0700) != 0 && errno != EEXIST))
            return 0;
        archive_kind = cbs_archive_probe(source->verified_path);
        if (archive_kind == 0) {
            if (!preserve_source_file(source, destination,
                                      recipe_path, recipe_source, location))
                return 0;
            continue;
        }
        if (!cbs_extract_archive(source->verified_path, destination,
                                 source->name, recipe_path, recipe_source,
                                 location))
            return 0;
    }
    return 1;
}

int cbs_prepare_sources(CbsSourceSet *set, const char *cache_directory,
                        const char *source_root, const CbsFetchService *service,
                        const char *recipe_path, const char *recipe_source,
                        CbsLocation location) {
    return cbs_prepare_sources_with_events(
        set, cache_directory, source_root, service, recipe_path, recipe_source,
        location, NULL);
}
