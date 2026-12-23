#define _POSIX_C_SOURCE 200809L

/* Regression tests for confined filesystem operations and glob handling. */
#include "cbs.h"
#include "temp.h"

#include <elf.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char *read_file(const char *path, size_t *length) {
    FILE *file = fopen(path, "rb");
    long size;
    char *source;

    if (file == NULL || fseek(file, 0, SEEK_END) != 0 ||
        (size = ftell(file)) < 0 || fseek(file, 0, SEEK_SET) != 0) {
        if (file != NULL)
            fclose(file);
        return NULL;
    }
    source = cbs_allocate((size_t)size + 1);
    if (fread(source, 1, (size_t)size, file) != (size_t)size) {
        fclose(file);
        free(source);
        return NULL;
    }
    fclose(file);
    source[size] = '\0';
    *length = (size_t)size;
    return source;
}

static CbsNode *find_phase(CbsNode *document, const char *name) {
    CbsNode *package = document->children[0];
    size_t index;

    for (index = 0; index < package->child_count; ++index) {
        CbsNode *item = package->children[index];
        if (item->kind == CBS_NODE_PHASE && strcmp(item->name, name) == 0)
            return item;
    }
    return NULL;
}

static const char *filesystem_kind(CbsNodeKind kind) {
    switch (kind) {
    case CBS_NODE_MKDIR:
        return "mkdir";
    case CBS_NODE_WRITE:
        return "write";
    case CBS_NODE_COPY:
        return "copy";
    case CBS_NODE_MOVE:
        return "move";
    case CBS_NODE_REMOVE:
        return "remove";
    case CBS_NODE_CHMOD:
        return "chmod";
    case CBS_NODE_SYMLINK:
        return "symlink";
    case CBS_NODE_STAGE:
        return "stage";
    case CBS_NODE_REPLACE:
        return "replace";
    case CBS_NODE_INSERT:
        return "insert";
    default:
        return "filesystem operation";
    }
}

static int path_join(char *buffer, size_t size, const char *left,
                     const char *right) {
    return snprintf(buffer, size, "%s/%s", left, right) < (int)size;
}

/* Create a regular file with known contents, for sources a test declares. */
static int write_regular(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    int ok;
    if (file == NULL)
        return 0;
    ok = fputs(text, file) >= 0;
    return fclose(file) == 0 && ok;
}

/* Write the smallest static executable the observer accepts: an ELF64 header
 * and one loadable segment, with no dynamic section and no interpreter. */
static int write_static_elf(const char *path) {
    Elf64_Ehdr header;
    Elf64_Phdr segment;
    FILE *file = fopen(path, "wb");
    int ok;

    if (file == NULL)
        return 0;
    memset(&header, 0, sizeof(header));
    memcpy(header.e_ident, ELFMAG, SELFMAG);
    header.e_ident[EI_CLASS] = ELFCLASS64;
    header.e_ident[EI_DATA] = ELFDATA2LSB;
    header.e_ident[EI_VERSION] = EV_CURRENT;
    header.e_type = ET_EXEC;
    header.e_machine = EM_X86_64;
    header.e_version = EV_CURRENT;
    header.e_phoff = sizeof(header);
    header.e_ehsize = sizeof(header);
    header.e_phentsize = sizeof(segment);
    header.e_phnum = 1;
    memset(&segment, 0, sizeof(segment));
    segment.p_type = PT_LOAD;
    ok = fwrite(&header, sizeof(header), 1, file) == 1 &&
         fwrite(&segment, sizeof(segment), 1, file) == 1;
    return fclose(file) == 0 && ok;
}

static int regular_with(const char *path, const char *expected, mode_t mode) {
    struct stat status;
    char content[64];
    FILE *file;
    size_t length = strlen(expected);

    if (lstat(path, &status) != 0 || !S_ISREG(status.st_mode) ||
        (status.st_mode & 07777) != mode)
        return 0;
    file = fopen(path, "rb");
    if (file == NULL || fread(content, 1, length + 1, file) != length) {
        if (file != NULL)
            fclose(file);
        return 0;
    }
    fclose(file);
    return memcmp(content, expected, length) == 0;
}

/* The test root, and the stderr capture file written under it. Both are
 * file scope so main can remove the root after run_test returns. */
static char base[4096];
static const char *capture_root;

static int expect_failure(const CbsNode *operation,
                          const CbsExecutionContext *context,
                          const char *fragment) {
    TestCapture capture;
    int result;
    char output[2048];

    if (!test_capture_begin(&capture, capture_root))
        return 0;
    result = cbs_execute_filesystem(operation, context);
    test_capture_end(&capture, output, sizeof(output));
    return !result && strstr(output, "CPDL-E4004") != NULL &&
           (fragment == NULL || strstr(output, fragment) != NULL);
}

/* Run `links PATH { KIND "LIBRARY" }`, capturing the diagnostic it writes. */
static int run_links(const CbsExecutionContext *context, const char *path,
                     const char *kind, const char *library, char *output,
                     size_t output_size) {
    CbsNode property, links;
    CbsNode *children[1];
    TestCapture capture;
    int result;

    memset(&property, 0, sizeof(property));
    property.kind = CBS_NODE_PROPERTY;
    property.name = (char *)kind;
    property.value = (char *)library;
    children[0] = &property;
    memset(&links, 0, sizeof(links));
    links.kind = CBS_NODE_LINKS;
    links.value = (char *)path;
    links.children = children;
    links.child_count = 1;
    if (!test_capture_begin(&capture, capture_root))
        return -1;
    result = cbs_execute_links(&links, context);
    test_capture_end(&capture, output, output_size);
    return result;
}

static int expect_edit_failure(const CbsNode *operation,
                               const CbsExecutionContext *context) {
    return !cbs_execute_edit_assertion(operation, context);
}

/* Assert one condition, failing at the line that broke. */
#define CHECK_FS(condition)                                                  \
    do {                                                                     \
        if (!(condition))                                                    \
            FS_FAIL();                                                       \
    } while (0)

static int run_test(const char *recipe_path) {
    char src[4160], build[4160], dest[4160], outside[4160], path[4160],
        target[64];
    char *source;
    size_t source_length;
    CbsTokenList tokens;
    CbsNode *document = NULL;
    CbsNode *phase;
    CbsExecutionContext context;
    CbsNamedSource named_source;
    CbsNode escape;
    CbsNode links, needs;
    CbsNode *link_children[1];
    char executable[4160], cwd[4160], usr_triplet[4160], lib_triplet[4160];
    struct stat status;
    ssize_t target_length;
    size_t index;
    char *triplet;
    int result = 1;

#define FS_FAIL()                                                            \
    do {                                                                     \
        fprintf(stderr,                                                      \
                "filesystem execution tests: failure at fs-test.c:%d\n", \
                __LINE__);                                                   \
        goto cleanup;                                                         \
    } while (0)

    memset(&tokens, 0, sizeof(tokens));
    if (!test_temp_root(base, sizeof(base), "cbs-fs-test"))
        return 1;
    capture_root = base;
    if (!path_join(src, sizeof(src), base, "src") ||
        !path_join(build, sizeof(build), base, "build") ||
        !path_join(dest, sizeof(dest), base, "dest") ||
        !path_join(outside, sizeof(outside), base, "outside") ||
        mkdir(src, 0755) != 0 || mkdir(build, 0755) != 0 ||
        mkdir(dest, 0755) != 0 || mkdir(outside, 0755) != 0)
        return 1;
    source = read_file(recipe_path, &source_length);
    if (source == NULL || !cbs_lex(recipe_path, source, source_length, &tokens))
        return 1;
    document = cbs_parse(recipe_path, source, source_length, &tokens);
    if (document == NULL || !cbs_validate(document, recipe_path, source))
        FS_FAIL();
    phase = find_phase(document, "build");
    if (phase == NULL)
        FS_FAIL();
    memset(&context, 0, sizeof(context));
    context.recipe_path = recipe_path;
    context.recipe_source = source;
    context.name = "filesystem-test";
    context.version = "1";
    context.release = 1;
    context.arch = "x86_64";
    context.src = src;
    context.build = build;
    context.dest = dest;
    context.jobs = 1;
    context.working_directory = src;
    path_join(path, sizeof(path), src, "payload");
    named_source.name = "payload";
    named_source.path = path;
    context.sources = &named_source;
    context.source_count = 1;

    /* mkdir remains recursive by default; leaf is the strict opt-in. */
    {
        CbsNode leaf;
        memset(&leaf, 0, sizeof(leaf));
        leaf.kind = CBS_NODE_MKDIR;
        leaf.value = "${build}/leaf-default/missing";
        leaf.selector_glob = 1;
        if (!expect_failure(&leaf, &context, "leaf-default"))
            FS_FAIL();
    }
    for (index = 0; index < phase->child_count; ++index) {
        CbsNode *operation = phase->children[index];
        int operation_result;
        if ((operation->kind == CBS_NODE_COPY ||
             operation->kind == CBS_NODE_REMOVE) && operation->second_flag) {
            TestCapture capture;
            char diagnostic[2048];
            if (!test_capture_begin(&capture, capture_root))
                FS_FAIL();
            operation_result = cbs_execute_filesystem(operation, &context);
            test_capture_end(&capture, diagnostic, sizeof(diagnostic));
            if (!operation_result || (!operation->flag &&
                                      strstr(diagnostic, "no-such-file.txt") == NULL) ||
                (operation->flag && diagnostic[0] != '\0')) {
                fprintf(stderr,
                        "filesystem execution tests: failure at operation "
                        "%zu (%s `%s`)\n%s",
                        index, filesystem_kind(operation->kind),
                        operation->value == NULL ? "" : operation->value,
                        diagnostic);
                FS_FAIL();
            }
        } else if (operation->kind == CBS_NODE_REPLACE ||
            operation->kind == CBS_NODE_INSERT)
            operation_result = cbs_execute_edit_assertion(operation, &context);
        else
            operation_result = cbs_execute_filesystem(operation, &context);
        if (!operation_result) {
            fprintf(stderr,
                    "filesystem execution tests: failure at operation "
                    "%zu (%s `%s`)\n",
                    index, filesystem_kind(operation->kind),
                    operation->value == NULL ? "" : operation->value);
            FS_FAIL();
        }
    }
    if (!path_join(path, sizeof(path), build, "block.txt") ||
        !regular_with(path, "literal ${not_a_binding}\n", 0644))
        FS_FAIL();
    if (!path_join(path, sizeof(path), build, "parent-opt-in/leaf") ||
        lstat(path, &status) != 0 || !S_ISDIR(status.st_mode))
        FS_FAIL();
    if (!path_join(path, sizeof(path), build, "default-recursive/a/b") ||
        lstat(path, &status) != 0 || !S_ISDIR(status.st_mode))
        FS_FAIL();

    /* Regression for #201: a matching DT_NEEDED entry must be retained in
     * the observed set before required-library checks run. */
    if (getcwd(cwd, sizeof(cwd)) == NULL ||
        !path_join(executable, sizeof(executable), cwd, "cbs") ||
        !path_join(path, sizeof(path), src, "linked-cbs") ||
        symlink(executable, path) != 0)
        FS_FAIL();
    memset(&needs, 0, sizeof(needs));
    needs.kind = CBS_NODE_PROPERTY;
    needs.name = "needs";
    needs.value = "libc.so.6";
    link_children[0] = &needs;
    memset(&links, 0, sizeof(links));
    links.kind = CBS_NODE_LINKS;
    links.value = "${src}/linked-cbs";
    links.children = link_children;
    links.child_count = 1;
    if (!cbs_execute_links(&links, &context))
        FS_FAIL();

    /* Only that positive case was tested.  The failure paths are what a recipe
     * relies on `links` to produce, and the manual now documents them, so each
     * is asserted here: a missing needed library, a forbidden library that is
     * present, a forbidden one that is absent, and a file that is not an ELF
     * object, whose diagnostic used to print whatever errno an earlier call
     * left behind ("File exists" for a shell script). */
    {
        char links_output[2048];

        CHECK_FS(run_links(&context, "${src}/linked-cbs", "needs",
                           "libnope.so.9", links_output,
                           sizeof(links_output)) == 0 &&
                 strstr(links_output, "CPDL-E4005") != NULL &&
                 strstr(links_output,
                        "missing required library `libnope.so.9`") != NULL);
        CHECK_FS(run_links(&context, "${src}/linked-cbs", "forbids",
                           "libc.so.6", links_output,
                           sizeof(links_output)) == 0 &&
                 strstr(links_output, "CPDL-E4005") != NULL &&
                 strstr(links_output, "forbidden library `libc.so.6`") != NULL);
        CHECK_FS(run_links(&context, "${src}/linked-cbs", "forbids",
                           "libnope.so.9", links_output,
                           sizeof(links_output)) == 1);
        CHECK_FS(path_join(path, sizeof(path), src, "script.sh") &&
                 write_regular(path, "#!/bin/sh\necho not an ELF object\n"));
        CHECK_FS(run_links(&context, "${src}/script.sh", "needs",
                           "libc.so.6", links_output,
                           sizeof(links_output)) == 0 &&
                 strstr(links_output,
                        "cannot inspect ELF dynamic dependencies") != NULL &&
                 strstr(links_output, "Exec format error") != NULL);

        /* A static executable loads no shared library, so `forbids` is true of
         * it and `needs` is not (#319, ADR-0039).  Before, both said `cannot
         * inspect`, and a static-pie, which has a dynamic section, already
         * answered this way: the same fact got two answers. */
        CHECK_FS(path_join(path, sizeof(path), src, "static") &&
                 write_static_elf(path));
        CHECK_FS(run_links(&context, "${src}/static", "forbids", "libc.so.6",
                           links_output, sizeof(links_output)) == 1);
        CHECK_FS(run_links(&context, "${src}/static", "needs", "libc.so.6",
                           links_output, sizeof(links_output)) == 0 &&
                 strstr(links_output, "CPDL-E4005") != NULL &&
                 strstr(links_output,
                        "missing required library `libc.so.6`") != NULL);
    }

    path_join(path, sizeof(path), build, "input");
    if (lstat(path, &status) != 0 || (status.st_mode & 07777) != 0700)
        FS_FAIL();
    path_join(path, sizeof(path), dest, "copied/a.txt");
    if (!regular_with(path, "alpha", 0644))
        FS_FAIL();
    path_join(path, sizeof(path), dest, "moved.txt");
    if (!regular_with(path, "beta", 0644))
        FS_FAIL();
    path_join(path, sizeof(path), build, "replace.txt");
    if (!regular_with(path, "new", 0640))
        FS_FAIL();
    path_join(path, sizeof(path), dest, "named-source");
    if (!regular_with(path, "named source", 0644))
        FS_FAIL();
    path_join(path, sizeof(path), dest, "tree-copy/root.txt");
    if (!regular_with(path, "root", 0600))
        FS_FAIL();
    path_join(path, sizeof(path), dest, "tree-copy/sub/nested.txt");
    if (!regular_with(path, "nested", 0610))
        FS_FAIL();
    path_join(path, sizeof(path), dest, "copied/a-link");
    target_length = readlink(path, target, sizeof(target) - 1);
    if (target_length != 5)
        FS_FAIL();
    target[target_length] = '\0';
    if (strcmp(target, "a.txt") != 0)
        FS_FAIL();
    path_join(path, sizeof(path), dest, "tree-copy/sub/root-link");
    target_length = readlink(path, target, sizeof(target) - 1);
    if (target_length != 11)
        FS_FAIL();
    target[target_length] = '\0';
    if (strcmp(target, "../root.txt") != 0)
        FS_FAIL();
    path_join(path, sizeof(path), build, "input/drop.tmp");
    if (lstat(path, &status) == 0 || errno != ENOENT)
        FS_FAIL();
    path_join(path, sizeof(path), build, "discard");
    if (lstat(path, &status) == 0 || errno != ENOENT)
        FS_FAIL();
    path_join(path, sizeof(path), build, "patterns/a.txt");
    if (!regular_with(path, "a", 0640))
        FS_FAIL();
    path_join(path, sizeof(path), build, "patterns/b.txt");
    if (!regular_with(path, "b", 0640))
        FS_FAIL();
    path_join(path, sizeof(path), build, "patterns/c.txt");
    if (!regular_with(path, "c", 0641))
        FS_FAIL();
    path_join(path, sizeof(path), build, "patterns/q.x");
    if (!regular_with(path, "q", 0642))
        FS_FAIL();
    path_join(path, sizeof(path), build, "patterns/literal*.txt");
    if (!regular_with(path, "star", 0644))
        FS_FAIL();
    path_join(path, sizeof(path), build, "bulk/a.txt");
    if (!regular_with(path, "new", 0644))
        FS_FAIL();
    path_join(path, sizeof(path), build, "bulk/z.txt");
    if (!regular_with(path, "new", 0644))
        FS_FAIL();
    path_join(path, sizeof(path), build, "terminal");
    if (lstat(path, &status) == 0 || errno != ENOENT)
        FS_FAIL();

    memset(&escape, 0, sizeof(escape));
    escape.kind = CBS_NODE_WRITE;
    escape.location.path = recipe_path;
    escape.location.line = 1;
    escape.location.column = 1;
    escape.value = "${dest}/../outside/escaped";
    escape.second_value = "bad";
    escape.flag = CBS_TOKEN_STRING;
    if (!expect_failure(&escape, &context, NULL))
        FS_FAIL();

    /* stage library: the first sandbox copy of libc.so.6 is shipped with its
     * mode, and the destination directory is created on demand. The test
     * assumes a glibc host, as the manual already does. */
    {
        const char *candidates[6];
        struct stat host;
        CbsNode missing;
        size_t candidate;
        int have_host = 0;
        triplet = cbs_resolve_value("${triplet}", CBS_TOKEN_STRING,
                                    &context);
        if (triplet == NULL ||
            snprintf(usr_triplet, sizeof(usr_triplet), "/usr/lib/%s/libc.so.6",
                     triplet) >= (int)sizeof(usr_triplet) ||
            snprintf(lib_triplet, sizeof(lib_triplet), "/lib/%s/libc.so.6",
                     triplet) >= (int)sizeof(lib_triplet)) {
            free(triplet);
            FS_FAIL();
        }
        candidates[0] = usr_triplet;
        candidates[1] = lib_triplet;
        candidates[2] = "/usr/lib/libc.so.6";
        candidates[3] = "/lib/libc.so.6";
        candidates[4] = "/usr/lib64/libc.so.6";
        candidates[5] = "/lib64/libc.so.6";
        for (candidate = 0; candidate < 6 && !have_host; ++candidate)
            have_host = stat(candidates[candidate], &host) == 0;
        free(triplet);
        if (!have_host)
            FS_FAIL();
        {
            char link_root[4160], target_root[4160], target_file[4160],
                link_file[4160], custom_library_path[8320];
            CbsNode symlinked;
            FILE *library_file;

            if (!path_join(link_root, sizeof(link_root), base, "lib-stage") ||
                !path_join(target_root, sizeof(target_root), base, "lib-target") ||
                !path_join(target_file, sizeof(target_file), target_root,
                           "libfixture.so") ||
                !path_join(link_file, sizeof(link_file), link_root,
                           "libfixture.so") ||
                mkdir(link_root, 0755) != 0 || mkdir(target_root, 0755) != 0)
                FS_FAIL();
            library_file = fopen(target_file, "wb");
            if (library_file == NULL || fputs("library bytes", library_file) == EOF ||
                fclose(library_file) != 0 ||
                symlink("../lib-target/libfixture.so", link_file) != 0 ||
                snprintf(custom_library_path, sizeof(custom_library_path),
                         "%s:%s", link_root, target_root) >=
                    (int)sizeof(custom_library_path))
                FS_FAIL();
            memset(&symlinked, 0, sizeof(symlinked));
            symlinked.kind = CBS_NODE_STAGE;
            symlinked.name = "library";
            symlinked.location.path = recipe_path;
            symlinked.location.line = 1;
            symlinked.location.column = 1;
            symlinked.value = "libfixture.so";
            symlinked.second_value = "${dest}/usr/lib";
            context.library_path = custom_library_path;
            if (!cbs_execute_filesystem(&symlinked, &context)) {
                FS_FAIL();
            }
            path_join(path, sizeof(path), dest, "usr/lib/libfixture.so");
            if (!regular_with(path, "library bytes", 0644)) {
                FS_FAIL();
            }
            context.library_path = NULL;
        }
        path_join(path, sizeof(path), dest, "usr/lib");
        if (lstat(path, &status) != 0 || !S_ISDIR(status.st_mode))
            FS_FAIL();
        path_join(path, sizeof(path), dest, "usr/lib/libc.so.6");
        if (lstat(path, &status) != 0 || !S_ISREG(status.st_mode) ||
            !S_ISREG(host.st_mode) ||
            (status.st_mode & 07777) != (host.st_mode & 07777) ||
            status.st_size != host.st_size)
            FS_FAIL();
        memset(&missing, 0, sizeof(missing));
        missing.kind = CBS_NODE_STAGE;
        missing.location.path = recipe_path;
        missing.location.line = 1;
        missing.location.column = 1;
        missing.value = "libcbs-not-here.so.9";
        missing.second_value = "${dest}/usr/lib";
        if (!expect_failure(&missing, &context,
                            "library is not in the build sandbox (searched "))
            FS_FAIL();
        missing.value = "../etc/passwd";
        if (!expect_failure(&missing, &context,
                            "stage library name must be a bare file name"))
            FS_FAIL();
    }

    {
        CbsNode mismatch;
        memset(&mismatch, 0, sizeof(mismatch));
        mismatch.kind = CBS_NODE_REPLACE;
        mismatch.location.path = recipe_path;
        mismatch.location.line = 1;
        mismatch.location.column = 1;
        mismatch.selector_glob = 1;
        mismatch.name = "${build}/bulk/*.txt";
        mismatch.value = "old";
        mismatch.flag = CBS_TOKEN_STRING;
        mismatch.second_value = "bad";
        mismatch.second_flag = CBS_TOKEN_STRING;
        mismatch.number = 1;
        if (!expect_edit_failure(&mismatch, &context)) {
            FS_FAIL();
        }
    }

    /* stage file/tree: sources are accepted only beneath an approved image
     * root, and the required provider is carried on the operation. */
    {
        char image[4160], image_bin[4160], image_share[4160], image_tree[4160],
            image_file[4160];
        char staged_file[4160], staged_tree_file[4160];
        CbsNode file_stage, tree_stage, provider;
        CbsNode *provider_children[1] = {&provider};
        FILE *file;

        if (!path_join(image, sizeof(image), base, "image") ||
            !path_join(image_bin, sizeof(image_bin), image, "bin") ||
            !path_join(image_share, sizeof(image_share), image, "share") ||
            !path_join(image_tree, sizeof(image_tree), image_share, "data") ||
            !path_join(image_file, sizeof(image_file), image_bin, "tool") ||
            mkdir(image, 0755) != 0 || mkdir(image_bin, 0755) != 0 ||
            mkdir(image_share, 0755) != 0 || mkdir(image_tree, 0755) != 0)
            FS_FAIL();
        file = fopen(image_file, "wb");
        if (file == NULL || fputs("staged tool", file) == EOF ||
            fclose(file) != 0)
            FS_FAIL();
        path_join(path, sizeof(path), image_tree, "answer");
        file = fopen(path, "wb");
        if (file == NULL || fputs("staged tree", file) == EOF ||
            fclose(file) != 0)
            FS_FAIL();
        context.command_path = image_bin;
        memset(&provider, 0, sizeof(provider));
        provider.kind = CBS_NODE_PROPERTY;
        provider.name = "from";
        provider.value = "tool-package";
        memset(&file_stage, 0, sizeof(file_stage));
        file_stage.kind = CBS_NODE_STAGE;
        file_stage.name = "file";
        file_stage.value = image_file;
        file_stage.second_value = "${dest}/usr/bin";
        file_stage.children = provider_children;
        file_stage.child_count = 1;
        if (!cbs_execute_filesystem(&file_stage, &context))
            FS_FAIL();
        path_join(staged_file, sizeof(staged_file), dest, "usr/bin/tool");
        if (!regular_with(staged_file, "staged tool", 0644))
            FS_FAIL();
        context.library_path = image_share;
        memset(&tree_stage, 0, sizeof(tree_stage));
        tree_stage.kind = CBS_NODE_STAGE;
        tree_stage.name = "tree";
        tree_stage.value = image_tree;
        tree_stage.second_value = "${dest}/usr/share";
        tree_stage.children = provider_children;
        tree_stage.child_count = 1;
        if (!cbs_execute_filesystem(&tree_stage, &context))
            FS_FAIL();
        path_join(staged_tree_file, sizeof(staged_tree_file), dest,
                  "usr/share/answer");
        if (!regular_with(staged_tree_file, "staged tree", 0644))
            FS_FAIL();
        context.command_path = NULL;
        context.library_path = NULL;
    }

    {
        CbsNode empty;
        memset(&empty, 0, sizeof(empty));
        empty.kind = CBS_NODE_REPLACE;
        empty.location.path = recipe_path;
        empty.location.line = 1;
        empty.location.column = 1;
        empty.selector_glob = 1;
        empty.name = "${build}/bulk/*.missing";
        empty.value = "old";
        empty.flag = CBS_TOKEN_STRING;
        empty.second_value = "bad";
        empty.second_flag = CBS_TOKEN_STRING;
        empty.number = 0;
        if (!expect_edit_failure(&empty, &context))
            FS_FAIL();
    }
    path_join(path, sizeof(path), outside, "escaped");
    if (lstat(path, &status) == 0)
        FS_FAIL();

    path_join(path, sizeof(path), dest, "linked-parent");
    if (symlink(outside, path) != 0)
        FS_FAIL();
    escape.value = "${dest}/linked-parent/escaped";
    /* Issue #287: a symbolic link in a parent position is the confinement
     * refusal, and keeps ELOOP so it stays distinguishable from a collision. */
    if (!expect_failure(&escape, &context, "Too many levels of symbolic links"))
        FS_FAIL();
    path_join(path, sizeof(path), outside, "escaped");
    if (lstat(path, &status) == 0)
        FS_FAIL();

    memset(&escape, 0, sizeof(escape));
    escape.location.path = recipe_path;
    escape.location.line = 1;
    escape.location.column = 1;
    escape.kind = CBS_NODE_COPY;
    escape.value = "${build}/input";
    escape.second_value = "${dest}/directory-copy";
    if (!expect_failure(&escape, &context, NULL))
        FS_FAIL();

    escape.kind = CBS_NODE_REMOVE;
    escape.value = "${build}/input";
    escape.second_value = NULL;
    if (!expect_failure(&escape, &context, NULL))
        FS_FAIL();

    escape.value = "${build}/input/*.missing";
    escape.flag = 1;
    if (!expect_failure(&escape, &context, NULL))
        FS_FAIL();

    escape.kind = CBS_NODE_COPY;
    escape.value = "${build}/input/*.txt";
    escape.second_value = "${dest}/moved.txt";
    if (!expect_failure(&escape, &context, NULL))
        FS_FAIL();

    escape.kind = CBS_NODE_CHMOD;
    escape.value = "${dest}/copied/a-link";
    escape.second_value = "0777";
    escape.flag = 0;
    if (!expect_failure(&escape, &context, NULL))
        FS_FAIL();
    path_join(path, sizeof(path), dest, "copied/a.txt");
    if (!regular_with(path, "alpha", 0644))
        FS_FAIL();

    escape.kind = CBS_NODE_SYMLINK;
    escape.value = "target";
    escape.second_value = "${dest}/copied/a-link";
    if (!expect_failure(&escape, &context, NULL))
        FS_FAIL();

    /* Issue #295: materialize is the third most-used operation in the real
     * corpus -- 3219 uses, behind only run and require -- and had exactly one
     * success-path line in the whole suite.  Its refusals are a contract:
     * CPDL 1.0 4.5 says it cannot read an arbitrary cache path and cannot
     * follow a source symlink, and nothing asserted either. */
    {
        CbsNode materialize;
        CbsNamedSource verified[1];
        const CbsNamedSource *saved_sources = context.sources;
        size_t saved_count = context.source_count;
        char declared_source[4160], undeclared_source[4160];
        char linked_source[4160], directory_source[4160];
        TestCapture materialize_capture;
        char materialize_output[2048];
        int refusals;

        snprintf(declared_source, sizeof(declared_source), "%s/declared-source",
                 src);
        snprintf(undeclared_source, sizeof(undeclared_source),
                 "%s/undeclared-source", src);
        snprintf(linked_source, sizeof(linked_source), "%s/linked-source", src);
        snprintf(directory_source, sizeof(directory_source),
                 "%s/directory-source", src);
        CHECK_FS(write_regular(declared_source, "config\n"));
        CHECK_FS(write_regular(undeclared_source, "config\n"));
        CHECK_FS(symlink(declared_source, linked_source) == 0);
        CHECK_FS(mkdir(directory_source, 0755) == 0);

        verified[0].name = "config";
        verified[0].path = declared_source;
        context.sources = verified;
        context.source_count = 1;

        memset(&materialize, 0, sizeof(materialize));
        materialize.location.path = recipe_path;
        materialize.location.line = 1;
        materialize.location.column = 1;
        materialize.kind = CBS_NODE_MATERIALIZE;
        materialize.second_value = "${build}/materialized";

        /* The success path first, so the refusals below cannot pass vacuously.
         * A recipe names a source by reference, not by path. */
        materialize.value = "$source.config";
        CHECK_FS(cbs_execute_materialize(&materialize, &context));
        snprintf(path, sizeof(path), "%s/materialized", build);
        CHECK_FS(regular_with(path, "config\n", 0644));

        /* Each refusal emits CPDL-E4004, so capture while asserting them. */
        CHECK_FS(test_capture_begin(&materialize_capture, capture_root));
        refusals = 0;
        /* "cannot read an arbitrary cache path": a readable regular file that
         * is simply not a declared source. */
        materialize.value = undeclared_source;
        refusals += !cbs_execute_materialize(&materialize, &context);
        /* An undeclared reference resolves to nothing. */
        materialize.value = "$source.nosuch";
        refusals += !cbs_execute_materialize(&materialize, &context);
        /* "cannot follow a source symlink" -- declared, and pointing at the
         * declared source, which is why the check is on the source itself and
         * not on what it resolves to. */
        verified[0].path = linked_source;
        materialize.value = "$source.config";
        refusals += !cbs_execute_materialize(&materialize, &context);
        /* A declared source that is not a regular file. */
        verified[0].path = directory_source;
        refusals += !cbs_execute_materialize(&materialize, &context);
        /* A destination that leaves the confined roots. */
        verified[0].path = declared_source;
        materialize.second_value = "${build}/../../escaped-materialize";
        refusals += !cbs_execute_materialize(&materialize, &context);
        test_capture_end(&materialize_capture, materialize_output,
                         sizeof(materialize_output));
        CHECK_FS(refusals == 5);
        CHECK_FS(strstr(materialize_output, "CPDL-E4004") != NULL);
        snprintf(path, sizeof(path), "%s/../../escaped-materialize", build);
        CHECK_FS(lstat(path, &status) != 0);

        /* Issue #296: a refusal names the operand that was refused.  The two
         * operands have fixed and different roles, so a destination failure
         * must not be reported against a source that is fine. */
        CHECK_FS(test_capture_begin(&materialize_capture, capture_root));
        materialize.value = "$source.config";
        materialize.second_value = "${build}/../../escaped-operand";
        refusals = !cbs_execute_materialize(&materialize, &context);
        test_capture_end(&materialize_capture, materialize_output,
                         sizeof(materialize_output));
        CHECK_FS(refusals == 1);
        CHECK_FS(strstr(materialize_output,
                        "${build}/../../escaped-operand") != NULL);
        CHECK_FS(strstr(materialize_output, "destination") != NULL);
        CHECK_FS(strstr(materialize_output, "$source.config") == NULL);

        /* A source refusal still names the source reference. */
        CHECK_FS(test_capture_begin(&materialize_capture, capture_root));
        materialize.value = "$source.nosuch";
        materialize.second_value = "${build}/unreached";
        refusals = !cbs_execute_materialize(&materialize, &context);
        test_capture_end(&materialize_capture, materialize_output,
                         sizeof(materialize_output));
        CHECK_FS(refusals == 1);
        CHECK_FS(strstr(materialize_output, "$source.nosuch") != NULL);
        CHECK_FS(strstr(materialize_output, "verified source") != NULL);

        context.sources = saved_sources;
        context.source_count = saved_count;
    }

    /* Issue #285: a write stores its text's token kind in `second_flag`, and
     * the failure path once read that field as allow_failure.  Every failing
     * write therefore reported success and produced a package silently
     * missing the file, so assert the failure for both string kinds a write
     * can carry. */
    memset(&escape, 0, sizeof(escape));
    escape.location.path = recipe_path;
    escape.location.line = 1;
    escape.location.column = 1;
    escape.kind = CBS_NODE_WRITE;
    escape.value = "${dest}/copied/a.txt/child";
    escape.second_value = "content\n";
    escape.flag = CBS_TOKEN_STRING;
    escape.second_flag = CBS_TOKEN_STRING;
    if (!expect_failure(&escape, &context, NULL))
        FS_FAIL();
    path_join(path, sizeof(path), dest, "copied/a.txt/child");
    if (lstat(path, &status) == 0)
        FS_FAIL();
    escape.second_flag = CBS_TOKEN_BLOCK_STRING;
    if (!expect_failure(&escape, &context, NULL))
        FS_FAIL();

    /* Issue #287: a parent that is merely not a directory is an ordinary
     * collision, so it reports ENOTDIR.  Reporting ELOOP made it
     * indistinguishable from the confinement refusal asserted above. */
    escape.second_flag = CBS_TOKEN_STRING;
    if (!expect_failure(&escape, &context, "Not a directory"))
        FS_FAIL();

    /* Issue #287: every filesystem operation names the path it acts on in
     * `value` except symlink, whose `value` is the link's target text.  The
     * failure must name the link path, not the target. */
    memset(&escape, 0, sizeof(escape));
    escape.location.path = recipe_path;
    escape.location.line = 1;
    escape.location.column = 1;
    escape.kind = CBS_NODE_SYMLINK;
    escape.value = "the-target";
    escape.second_value = "${dest}/copied/a.txt/the-link";
    if (!expect_failure(&escape, &context, "${dest}/copied/a.txt/the-link"))
        FS_FAIL();

    /* allow_failure still works where the grammar offers it: an optional glob
     * that matches nothing is a successful no-op, not a failure. */
    memset(&escape, 0, sizeof(escape));
    escape.location.path = recipe_path;
    escape.location.line = 1;
    escape.location.column = 1;
    escape.kind = CBS_NODE_REMOVE;
    escape.value = "${build}/input/*.missing";
    escape.flag = 1;
    escape.allow_failure = 1;
    if (!cbs_execute_filesystem(&escape, &context))
        FS_FAIL();
    result = 0;

cleanup:
    cbs_node_destroy(document);
    cbs_token_list_destroy(&tokens);
    free(source);
    return result;
}

/* Exercise every supported confined filesystem operation. */
int main(int argc, char **argv) {
    if (argc != 2) {
        fputs("usage: fs-test RECIPE.cbs\n", stderr);
        return 2;
    }
    /* The assertions check exact file modes, which depend on the caller's
     * umask: under the usual per-user 0002 a staged library is 0664 and not
     * 0644, so the test failed on the v0.1.138 tag on any such host.  A test
     * states the umask it assumes. */
    umask(022);
    if (run_test(argv[1]) != 0) {
        fputs("filesystem execution tests: FAIL\n", stderr);
        test_remove_tree(base);
        return 1;
    }
    test_remove_tree(base);
    puts("filesystem execution tests: PASS (operations, globs, confinement, "
         "failure propagation, and staged sandbox libraries)");
    return 0;
}
