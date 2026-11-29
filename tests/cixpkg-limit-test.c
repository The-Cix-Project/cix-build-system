#define _POSIX_C_SOURCE 200809L

/* The CIXPKG section limit and the reasons an artifact is refused (#322).
 *
 * A package build passed every gate and was then refused by `verify`, because
 * the writer would produce an artifact whose payload passed 1 GiB, the one size
 * the verifier does not accept, and the refusal said only "artifact verification
 * failed".  Both halves are asserted here without building a gigabyte: the
 * writer is given a manifest that merely *declares* a size, and the verifier is
 * given a small artifact with a patched header.  Every reason the verifier can
 * give is produced by a case that triggers it. */
#include "cbs.h"
#include "temp.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
static char root[4096];

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            fprintf(stderr, "cixpkg-limit-test: %d: %s\n", __LINE__,          \
                    #condition);                                               \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

static void put_file(const char *relative, const char *text, size_t length) {
    char path[4096];
    FILE *file;

    snprintf(path, sizeof(path), "%s/%s", root, relative);
    file = fopen(path, "wb");
    if (file == NULL || fwrite(text, 1, length, file) != length ||
        fclose(file) != 0)
        ++failures;
}

static void path_of(char *out, size_t size, const char *relative) {
    snprintf(out, size, "%s/%s", root, relative);
}

/* The lowercase SHA-256 of `text`, the way the manifest spells it. */
static void digest_of(const char *text, char out[65]) {
    cbs_digest_text(text, strlen(text), out);
}

/* Wrap a hand-written manifest and the tree under root/tree into an artifact.
 * The writer does not judge the manifest's entries, so this is how a crafted
 * one reaches the verifier. */
static int wrap(const char *manifest_text, const char *artifact) {
    char manifest[4096], tree[4096], package[4096];

    put_file("manifest", manifest_text, strlen(manifest_text));
    path_of(manifest, sizeof(manifest), "manifest");
    path_of(tree, sizeof(tree), "tree");
    path_of(package, sizeof(package), artifact);
    return cbs_cixpkg_write_tree_with_flags_error(manifest, tree, package,
                                                  "limit-1-1-x86_64", 0, NULL,
                                                  0);
}

/* What the verifier says about `artifact`; returns whether it accepted it. */
static int verdict(const char *artifact, char *reason, size_t size) {
    char package[4096];

    path_of(package, sizeof(package), artifact);
    return cbs_cixpkg_verify_tree_error(package, NULL, 0, reason, size);
}

/* An artifact with `bytes` written over its header at `offset`. */
static int patched(const char *from, const char *to, size_t offset,
                   const unsigned char *bytes, size_t count) {
    char source[4096], target[4096];
    unsigned char *data;
    long length;
    FILE *file;

    path_of(source, sizeof(source), from);
    path_of(target, sizeof(target), to);
    file = fopen(source, "rb");
    if (file == NULL || fseek(file, 0, SEEK_END) != 0)
        return 0;
    length = ftell(file);
    rewind(file);
    data = malloc((size_t)length);
    if (data == NULL || fread(data, 1, (size_t)length, file) != (size_t)length) {
        fclose(file);
        free(data);
        return 0;
    }
    fclose(file);
    memcpy(data + offset, bytes, count);
    file = fopen(target, "wb");
    if (file == NULL || fwrite(data, 1, (size_t)length, file) != (size_t)length ||
        fclose(file) != 0) {
        free(data);
        return 0;
    }
    free(data);
    return 1;
}

static void le64(unsigned char out[8], uint64_t value) {
    int index;

    for (index = 0; index < 8; ++index)
        out[index] = (unsigned char)(value >> (8 * index));
}

/* Expect `artifact` refused with a reason containing `fragment`. */
static void refused(const char *artifact, const char *fragment) {
    char reason[512];

    if (verdict(artifact, reason, sizeof(reason)) ||
        strstr(reason, fragment) == NULL) {
        fprintf(stderr, "cixpkg-limit-test: %s: wanted a refusal saying '%s', "
                        "got '%s'\n",
                artifact, fragment, reason);
        ++failures;
    }
}

/* Craft one manifest, wrap it, and expect the verifier to give `fragment`. */
static void manifest_case(const char *label, const char *manifest_text,
                          const char *fragment) {
    if (!wrap(manifest_text, label)) {
        fprintf(stderr, "cixpkg-limit-test: %s: the writer refused\n", label);
        ++failures;
        return;
    }
    refused(label, fragment);
}

int main(void) {
    char dx[65], dxy[65], hex_target[] = "2e2e2f78", good_text[4096], line[4096];
    char package[4096], manifest[4096], tree[4096], reason[512];
    unsigned char field[8];
    struct stat status;
    const char *max_text = "1073741824-byte limit of a CIXPKG section";

    if (!test_temp_root(root, sizeof(root), "cbs-cixpkg-limit"))
        return 1;
    snprintf(line, sizeof(line), "%s/tree", root);
    mkdir(line, 0755);
    put_file("tree/a", "x", 1);
    put_file("tree/two", "xy", 2);
    digest_of("x", dx);
    digest_of("xy", dxy);
    path_of(manifest, sizeof(manifest), "manifest");
    path_of(tree, sizeof(tree), "tree");
    path_of(package, sizeof(package), "writer.cixpkg");

    /* The writer refuses a payload over the limit by what the manifest says,
     * before it opens a file: `big` does not exist, so opening it would fail
     * with no reason at all, and the reason is the proof it never tried. */
    snprintf(good_text, sizeof(good_text), "f 644 0 0 1073741825 %s big\n", dx);
    put_file("manifest", good_text, strlen(good_text));
    CHECK(!cbs_cixpkg_write_tree_with_flags_error(manifest, tree, package, "w",
                                                  0, reason, sizeof(reason)));
    CHECK(strstr(reason, "at least 1073741825 bytes") != NULL &&
          strstr(reason, max_text) != NULL);
    CHECK(stat(package, &status) != 0);

    /* The limit is a running total: two files that are each under it. */
    snprintf(good_text, sizeof(good_text),
             "f 644 0 0 629145600 %s a\nf 644 0 0 629145600 %s zzz-missing\n",
             dx, dx);
    put_file("manifest", good_text, strlen(good_text));
    CHECK(!cbs_cixpkg_write_tree_with_flags_error(manifest, tree, package, "w",
                                                  0, reason, sizeof(reason)));
    CHECK(strstr(reason, "at least 1258291200 bytes") != NULL);
    CHECK(stat(package, &status) != 0);

    /* Exactly the limit is not over it: the same check that refuses limit+1
     * accepts limit, so the writer and the verifier agree about the boundary. */
    snprintf(good_text, sizeof(good_text), "f 644 0 0 1073741824 %s a\n", dx);
    put_file("manifest", good_text, strlen(good_text));
    reason[0] = 'x';
    CHECK(cbs_cixpkg_write_tree_with_flags_error(manifest, tree, package, "w",
                                                 0, reason, sizeof(reason)));
    CHECK(reason[0] == '\0');
    unlink(package);

    /* A refusal the writer cannot name leaves the reason empty. */
    snprintf(good_text, sizeof(good_text), "f 644 0 0 1 %s missing\n", dx);
    put_file("manifest", good_text, strlen(good_text));
    reason[0] = 'x';
    CHECK(!cbs_cixpkg_write_tree_with_flags_error(manifest, tree, package, "w",
                                                  0, reason, sizeof(reason)));
    CHECK(reason[0] == '\0');

    /* A good artifact, then the verifier's reasons, one case each. */
    snprintf(good_text, sizeof(good_text), "f 644 0 0 1 %s a\nd 755 0 0 d\n", dx);
    CHECK(wrap(good_text, "good.cixpkg"));
    CHECK(verdict("good.cixpkg", reason, sizeof(reason)) && reason[0] == '\0');

    refused("does-not-exist.cixpkg", "cannot be read");
    put_file("short.cixpkg", "junk", 4);
    refused("short.cixpkg", "4 bytes, shorter than the 352-byte header");
    CHECK(patched("good.cixpkg", "magic.cixpkg", 0,
                  (const unsigned char *)"NOTCIXPK", 8));
    refused("magic.cixpkg", "not a CIXPKG v2 header");
    le64(field, 351);
    CHECK(patched("good.cixpkg", "length.cixpkg", 8, field, 8));
    refused("length.cixpkg", "header length is not 352");
    field[0] = 0x80;
    CHECK(patched("good.cixpkg", "flags.cixpkg", 224, field, 1));
    refused("flags.cixpkg", "unknown flag bits");
    le64(field, (uint64_t)CBS_CIXPKG_SECTION_MAX + 1);
    CHECK(patched("good.cixpkg", "mover.cixpkg", 16, field, 8));
    refused("mover.cixpkg", "the manifest is 1073741825 bytes, over the");
    CHECK(patched("good.cixpkg", "pover.cixpkg", 24, field, 8));
    refused("pover.cixpkg", "the payload is 1073741825 bytes, over the");
    refused("pover.cixpkg", max_text);
    /* The boundary the writer and the verifier share: exactly the limit is
     * not refused for its size, only later, for what it then fails to be. */
    le64(field, (uint64_t)CBS_CIXPKG_SECTION_MAX);
    CHECK(patched("good.cixpkg", "pat.cixpkg", 24, field, 8));
    CHECK(!verdict("pat.cixpkg", reason, sizeof(reason)) &&
          strstr(reason, "over the") == NULL &&
          strstr(reason, "does not decompress") != NULL);
    {
        char truncated[4096];
        FILE *source, *target;
        unsigned char data[400];
        size_t count;

        path_of(truncated, sizeof(truncated), "good.cixpkg");
        source = fopen(truncated, "rb");
        count = source == NULL ? 0 : fread(data, 1, sizeof(data), source);
        if (source != NULL)
            fclose(source);
        path_of(truncated, sizeof(truncated), "frame.cixpkg");
        target = fopen(truncated, "wb");
        if (count < 355 || target == NULL ||
            fwrite(data, 1, 355, target) != 355 || fclose(target) != 0)
            ++failures;
    }
    refused("frame.cixpkg", "not a complete zstd frame");
    le64(field, 1);
    CHECK(patched("good.cixpkg", "msize.cixpkg", 16, field, 8));
    refused("msize.cixpkg", "manifest does not decompress to its declared size");
    CHECK(patched("good.cixpkg", "mdigest.cixpkg", 32,
                  (const unsigned char *)"0000", 4));
    refused("mdigest.cixpkg", "the manifest digest does not match");
    le64(field, 5);
    CHECK(patched("good.cixpkg", "psize.cixpkg", 24, field, 8));
    refused("psize.cixpkg", "payload does not decompress to its declared size");
    CHECK(patched("good.cixpkg", "pdigest.cixpkg", 96,
                  (const unsigned char *)"0000", 4));
    refused("pdigest.cixpkg", "the payload digest does not match");

    /* Entry-level reasons, from crafted manifests.  Each names a line number
     * and nothing the manifest contains. */
    manifest_case("e-file.cixpkg", "f zz 0 0 1 00 a\n",
                  "manifest line 1 is not a valid file entry");
    snprintf(line, sizeof(line), "f 644 0 0 99 %s a\n", dx);
    manifest_case("e-past.cixpkg", line,
                  "manifest line 1 declares a file that runs past the payload");
    snprintf(line, sizeof(line), "f 644 0 0 1 %s a\n", dxy);
    manifest_case("e-digest.cixpkg", line,
                  "the file entry on manifest line 1 does not match its digest");
    manifest_case("e-dir.cixpkg", "d zz 0 0 d\n",
                  "manifest line 1 is not a valid directory entry");
    manifest_case("e-link.cixpkg", "l 777 0 0 d\n",
                  "manifest line 1 is not a valid symlink entry");
    snprintf(line, sizeof(line), "l 777 0 0 %s l\n", hex_target);
    manifest_case("e-target.cixpkg", line,
                  "the symlink on manifest line 1 has an unsafe target");
    manifest_case("e-meta.cixpkg", "m onlykey\n",
                  "manifest line 1 is not a valid metadata line");
    manifest_case("e-type.cixpkg", "x something\n",
                  "manifest line 1 has an unknown entry type");
    manifest_case("e-unsafe.cixpkg", "d 755 0 0 ../x\n",
                  "the path on manifest line 1 is unsafe or out of order");
    manifest_case("e-order.cixpkg", "d 755 0 0 b\nd 755 0 0 a\n",
                  "the path on manifest line 2 is unsafe or out of order");
    /* The file is two bytes but its entry accounts for one. */
    snprintf(line, sizeof(line), "f 644 0 0 1 %s two\n", dx);
    manifest_case("e-account.cixpkg", line,
                  "the manifest accounts for 1 of the 2 payload bytes");

    /* The reason never echoes the artifact: a hostile path or key must not
     * reach a diagnostic. */
    manifest_case("e-echo.cixpkg", "d 755 0 0 ../SECRET-PATH-FROM-ARTIFACT\n",
                  "unsafe or out of order");
    verdict("e-echo.cixpkg", reason, sizeof(reason));
    CHECK(strstr(reason, "SECRET") == NULL);

    test_remove_tree(root);
    if (failures != 0)
        return 1;
    puts("CIXPKG limit tests: PASS (writer and verifier share one limit, the "
         "writer refuses early, and every verifier reason is produced)");
    return 0;
}
