/* Reading a project's own lockfile (ADR-0041): the list a Cargo.lock pins, and
 * laying each crate out so cargo can use the directory offline. */
#include "cbs.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The most a lockfile may be, and the most entries it may pin: cixd's own
 * ceiling on sources, so a list that passes here is one it can take. */
#define LOCK_FILE_MAX (16UL * 1024UL * 1024UL)
#define LOCK_ENTRY_MAX 8192UL

/* The registry a stage 1 lock may name, in both spellings cargo writes. */
#define CRATES_REGISTRY "registry+https://github.com/rust-lang/crates.io-index"
#define CRATES_SPARSE "sparse+https://index.crates.io/"

/* One `[[package]]` table as it is read, before it is judged. */
typedef struct {
    char *name, *version, *source, *checksum;
} RawPackage;

static void raw_clear(RawPackage *raw) {
    free(raw->name);
    free(raw->version);
    free(raw->source);
    free(raw->checksum);
    memset(raw, 0, sizeof(*raw));
}

/* A crate name as cargo itself spells one, and short enough to be a path. */
static int valid_crate_name(const char *name) {
    size_t index, length = name == NULL ? 0 : strlen(name);

    if (length == 0 || length > 64 || name[0] == '-')
        return 0;
    for (index = 0; index < length; ++index)
        if (!((name[index] >= 'a' && name[index] <= 'z') ||
              (name[index] >= 'A' && name[index] <= 'Z') ||
              (name[index] >= '0' && name[index] <= '9') || name[index] == '-' ||
              name[index] == '_'))
            return 0;
    return 1;
}

/* A semver version: digits first, then only the characters semver allows. */
static int valid_crate_version(const char *version) {
    size_t index, length = version == NULL ? 0 : strlen(version);

    if (length == 0 || length > 64 || version[0] < '0' || version[0] > '9')
        return 0;
    for (index = 0; index < length; ++index)
        if (!((version[index] >= 'a' && version[index] <= 'z') ||
              (version[index] >= 'A' && version[index] <= 'Z') ||
              (version[index] >= '0' && version[index] <= '9') ||
              version[index] == '.' || version[index] == '-' ||
              version[index] == '+'))
            return 0;
    return 1;
}

static int valid_checksum(const char *checksum) {
    size_t index;

    if (checksum == NULL || strlen(checksum) != 64)
        return 0;
    for (index = 0; index < 64; ++index)
        if (!((checksum[index] >= '0' && checksum[index] <= '9') ||
              (checksum[index] >= 'a' && checksum[index] <= 'f')))
            return 0;
    return 1;
}

/* Say why a lock was refused.  The dependency comes first: the operator sees
 * the first few hundred characters when a package stops. */
static void refuse(char *error, size_t size, const char *dependency,
                   const char *format, const char *detail) {
    char text[1024];

    snprintf(text, sizeof(text), format, detail == NULL ? "" : detail);
    snprintf(error, size, "dependency `%s`: %s", dependency, text);
}

/* Judge one table and, when it is a registry crate, add it to the list. */
static int take_package(RawPackage *raw, CbsLockList *list, size_t *capacity,
                        char *error, size_t size) {
    CbsLockEntry *entry;
    char escaped[160], url[512];
    size_t index, used;

    if (raw->name == NULL) {
        if (raw->version == NULL && raw->source == NULL)
            return 1;
        snprintf(error, size, "a package in the lock has no name");
        return 0;
    }
    if (raw->source == NULL) {
        raw_clear(raw);
        return 1;
    }
    if (strncmp(raw->source, "git+", 4) == 0) {
        refuse(error, size, raw->name,
               "is a git dependency (%s), which this lock reader does not take yet",
               raw->source + 4);
        return 0;
    }
    if (strcmp(raw->source, CRATES_REGISTRY) != 0 &&
        strcmp(raw->source, CRATES_SPARSE) != 0) {
        refuse(error, size, raw->name,
               "comes from a registry other than crates.io (%s)", raw->source);
        return 0;
    }
    if (!valid_crate_name(raw->name)) {
        refuse(error, size, raw->name, "is not a crate name cargo allows%s",
               NULL);
        return 0;
    }
    if (!valid_crate_version(raw->version)) {
        refuse(error, size, raw->name,
               "has a version that is not a plain semver string (%s)",
               raw->version);
        return 0;
    }
    if (raw->checksum == NULL) {
        refuse(error, size, raw->name,
               "has no checksum in the lock (version %s)", raw->version);
        return 0;
    }
    if (!valid_checksum(raw->checksum)) {
        refuse(error, size, raw->name,
               "has a checksum that is not 64 lowercase hex digits (%s)",
               raw->version);
        return 0;
    }
    if (list->count >= LOCK_ENTRY_MAX) {
        snprintf(error, size, "the lock pins more than %lu crates",
                 LOCK_ENTRY_MAX);
        return 0;
    }
    if (list->count == *capacity) {
        *capacity = *capacity == 0 ? 64 : *capacity * 2;
        list->entries = cbs_reallocate(list->entries,
                                       *capacity * sizeof(*list->entries));
    }
    entry = &list->entries[list->count++];
    memset(entry, 0, sizeof(*entry));
    snprintf(url, sizeof(url), "%s-%s", raw->name, raw->version);
    entry->name = cbs_duplicate(url);
    entry->crate = raw->name;
    entry->version = raw->version;
    raw->name = raw->version = NULL;
    memcpy(entry->checksum, raw->checksum, 65);
    snprintf(url, sizeof(url), "https://static.crates.io/crates/%s/%s.crate",
             entry->crate, entry->name);
    entry->urls[0] = cbs_duplicate(url);
    /* The API form wants a `+` in a version written as %2B. */
    for (index = 0, used = 0; entry->version[index] != '\0' && used < 150;
         ++index) {
        if (entry->version[index] == '+') {
            memcpy(escaped + used, "%2B", 3);
            used += 3;
        } else {
            escaped[used++] = entry->version[index];
        }
    }
    escaped[used] = '\0';
    snprintf(url, sizeof(url), "https://crates.io/api/v1/crates/%s/%s/download",
             entry->crate, escaped);
    entry->urls[1] = cbs_duplicate(url);
    raw_clear(raw);
    return 1;
}

/* If LINE is `KEY = "VALUE"`, return a copy of VALUE; NULL otherwise. */
static char *string_field(const char *line, const char *key) {
    size_t length = strlen(key), value_length;
    const char *start;

    if (strncmp(line, key, length) != 0 || strncmp(line + length, " = \"", 4))
        return NULL;
    start = line + length + 4;
    value_length = strlen(start);
    if (value_length == 0 || start[value_length - 1] != '"' ||
        memchr(start, '\\', value_length) != NULL)
        return NULL;
    value_length -= 1;
    if (memchr(start, '"', value_length) != NULL)
        return NULL;
    {
        char *value = cbs_allocate(value_length + 1);
        memcpy(value, start, value_length);
        value[value_length] = '\0';
        return value;
    }
}

static int compare_entries(const void *left, const void *right) {
    return strcmp(((const CbsLockEntry *)left)->name,
                  ((const CbsLockEntry *)right)->name);
}

void cbs_lock_list_destroy(CbsLockList *list) {
    size_t index;

    for (index = 0; list != NULL && index < list->count; ++index) {
        free(list->entries[index].name);
        free(list->entries[index].crate);
        free(list->entries[index].version);
        free(list->entries[index].urls[0]);
        free(list->entries[index].urls[1]);
    }
    if (list != NULL) {
        free(list->entries);
        memset(list, 0, sizeof(*list));
    }
}

int cbs_lock_parse_cargo(const char *text, size_t length, CbsLockList *list,
                         char *error, size_t size) {
    RawPackage raw;
    size_t capacity = 0, position = 0, index;
    int in_package = 0;

    memset(list, 0, sizeof(*list));
    memset(&raw, 0, sizeof(raw));
    if (length > LOCK_FILE_MAX) {
        snprintf(error, size, "the lockfile is larger than %lu bytes",
                 LOCK_FILE_MAX);
        return 0;
    }
    while (position <= length) {
        const char *end = memchr(text + position, '\n', length - position);
        size_t line_length = end == NULL ? length - position
                                         : (size_t)(end - (text + position));
        char *line = cbs_allocate(line_length + 1);
        char *value;
        size_t consumed = line_length + 1;

        memcpy(line, text + position, line_length);
        line[line_length] = '\0';
        if (line_length > 0 && line[line_length - 1] == '\r')
            line[--line_length] = '\0';
        position += consumed;
        if (strcmp(line, "[[package]]") == 0) {
            if (in_package && !take_package(&raw, list, &capacity, error, size))
                goto failure_line;
            in_package = 1;
        } else if (line[0] == '[') {
            if (in_package && !take_package(&raw, list, &capacity, error, size))
                goto failure_line;
            in_package = 0;
        } else if (in_package) {
            if ((value = string_field(line, "name")) != NULL) {
                free(raw.name);
                raw.name = value;
            } else if ((value = string_field(line, "version")) != NULL) {
                free(raw.version);
                raw.version = value;
            } else if ((value = string_field(line, "source")) != NULL) {
                free(raw.source);
                raw.source = value;
            } else if ((value = string_field(line, "checksum")) != NULL) {
                free(raw.checksum);
                raw.checksum = value;
            }
        }
        free(line);
        if (end == NULL)
            break;
        continue;
    failure_line:
        free(line);
        raw_clear(&raw);
        cbs_lock_list_destroy(list);
        return 0;
    }
    if (in_package && !take_package(&raw, list, &capacity, error, size)) {
        raw_clear(&raw);
        cbs_lock_list_destroy(list);
        return 0;
    }
    qsort(list->entries, list->count, sizeof(*list->entries), compare_entries);
    for (index = 1; index < list->count; ++index)
        if (strcmp(list->entries[index - 1].name, list->entries[index].name) ==
            0) {
            refuse(error, size, list->entries[index].crate,
                   "is pinned twice at version %s; two entries cannot share "
                   "one directory",
                   list->entries[index].version);
            cbs_lock_list_destroy(list);
            return 0;
        }
    return 1;
}

/* Remove a tree we made, depth first, never following a link. */
static void remove_tree(const char *path) {
    struct stat status;
    DIR *directory;
    struct dirent *item;
    char child[4096];

    if (lstat(path, &status) != 0)
        return;
    if (!S_ISDIR(status.st_mode)) {
        unlink(path);
        return;
    }
    directory = opendir(path);
    if (directory != NULL) {
        while ((item = readdir(directory)) != NULL) {
            if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0)
                continue;
            if (snprintf(child, sizeof(child), "%s/%s", path, item->d_name) <
                (int)sizeof(child))
                remove_tree(child);
        }
        closedir(directory);
    }
    rmdir(path);
}

int cbs_lock_read_archive(const char *archive_path, const char *member,
                          const char *scratch_parent, CbsLockList *list,
                          char *error, size_t size, const char *recipe_path,
                          const char *recipe_source, CbsLocation location) {
    char scratch[4096], path[4200];
    const char *members[1];
    struct stat status;
    FILE *file;
    char *text;
    size_t length;
    int ok;

    memset(list, 0, sizeof(*list));
    if (snprintf(scratch, sizeof(scratch), "%s/.cbs-lock-XXXXXX",
                 scratch_parent) >= (int)sizeof(scratch) ||
        mkdtemp(scratch) == NULL) {
        snprintf(error, size, "cannot make a scratch directory in %s: %s",
                 scratch_parent, strerror(errno));
        return 0;
    }
    members[0] = member;
    if (!cbs_extract_archive_members(archive_path, scratch, members, 1,
                                     "lock", recipe_path, recipe_source,
                                     location)) {
        snprintf(error, size, "the lockfile `%s` cannot be read from the archive",
                 member);
        remove_tree(scratch);
        return 0;
    }
    snprintf(path, sizeof(path), "%s/%s", scratch, member);
    if (lstat(path, &status) != 0 || !S_ISREG(status.st_mode)) {
        snprintf(error, size, "the lockfile `%s` is not a regular file", member);
        remove_tree(scratch);
        return 0;
    }
    if ((unsigned long)status.st_size > LOCK_FILE_MAX) {
        snprintf(error, size, "the lockfile `%s` is larger than %lu bytes",
                 member, LOCK_FILE_MAX);
        remove_tree(scratch);
        return 0;
    }
    file = fopen(path, "rb");
    text = cbs_allocate((size_t)status.st_size + 1);
    length = file == NULL ? 0 : fread(text, 1, (size_t)status.st_size, file);
    if (file != NULL)
        fclose(file);
    ok = file != NULL && length == (size_t)status.st_size;
    if (!ok)
        snprintf(error, size, "the lockfile `%s` cannot be read", member);
    else
        ok = cbs_lock_parse_cargo(text, length, list, error, size);
    free(text);
    remove_tree(scratch);
    return ok;
}

int cbs_lock_unpack_crate(const CbsLockEntry *entry, const char *archive_path,
                          const char *into, const char *scratch_parent,
                          char *error, size_t size, const char *recipe_path,
                          const char *recipe_source, CbsLocation location) {
    char scratch[4096], from[4200], to[4200], json[4400];
    struct stat status;
    DIR *directory;
    struct dirent *item;
    size_t found = 0;
    int descriptor, length, ok = 0;

    if (snprintf(scratch, sizeof(scratch), "%s/.cbs-crate-XXXXXX",
                 scratch_parent) >= (int)sizeof(scratch) ||
        mkdtemp(scratch) == NULL) {
        snprintf(error, size, "cannot make a scratch directory: %s",
                 strerror(errno));
        return 0;
    }
    if (!cbs_extract_archive(archive_path, scratch, entry->name, recipe_path,
                             recipe_source, location)) {
        snprintf(error, size, "crate %s cannot be unpacked", entry->name);
        goto done;
    }
    /* The checksum says these are the lock's bytes, not that they are well
     * behaved: one top directory, named for the crate, and nothing else. */
    directory = opendir(scratch);
    if (directory != NULL) {
        while ((item = readdir(directory)) != NULL) {
            if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0)
                continue;
            if (strcmp(item->d_name, entry->name) != 0)
                found += 2;
            else
                found += 1;
        }
        closedir(directory);
    }
    snprintf(from, sizeof(from), "%s/%s", scratch, entry->name);
    if (found != 1 || lstat(from, &status) != 0 || !S_ISDIR(status.st_mode)) {
        snprintf(error, size,
                 "crate %s must unpack to one top directory named %s", entry->name,
                 entry->name);
        goto done;
    }
    if (snprintf(to, sizeof(to), "%s/%s", into, entry->name) >=
            (int)sizeof(to) ||
        rename(from, to) != 0) {
        snprintf(error, size, "crate %s cannot be placed in the vendor tree: %s",
                 entry->name, strerror(errno));
        goto done;
    }
    length = snprintf(json, sizeof(json),
                      "{\"files\":{},\"package\":\"%s\"}\n", entry->checksum);
    if (snprintf(from, sizeof(from), "%s/.cargo-checksum.json", to) >=
        (int)sizeof(from))
        goto done;
    descriptor = open(from, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (descriptor < 0 || write(descriptor, json, (size_t)length) != length ||
        close(descriptor) != 0) {
        snprintf(error, size,
                 "crate %s cannot take its .cargo-checksum.json (a crate that "
                 "ships one is refused)",
                 entry->name);
        goto done;
    }
    ok = 1;
done:
    remove_tree(scratch);
    return ok;
}

int cbs_lock_write_config(const char *into, char *error, size_t size) {
    char path[4200];
    FILE *file;

    if (strpbrk(into, "\"\\\n") != NULL ||
        snprintf(path, sizeof(path), "%s.config.toml", into) >= (int)sizeof(path)) {
        snprintf(error, size, "the vendor path cannot be written into a cargo "
                              "configuration");
        return 0;
    }
    file = fopen(path, "wbx");
    if (file == NULL ||
        fprintf(file,
                "[net]\noffline = true\n\n[source.crates-io]\nreplace-with = "
                "\"vendored-sources\"\n\n[source.vendored-sources]\ndirectory = "
                "\"%s\"\n",
                into) < 0 ||
        fclose(file) != 0) {
        snprintf(error, size, "cannot write %s: %s", path, strerror(errno));
        return 0;
    }
    return 1;
}
