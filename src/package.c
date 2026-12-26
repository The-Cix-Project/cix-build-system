/* High-level build-to-manifest-to-CIXPKG package pipelines. */
#include "cbs.h"
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zstd.h>

static int valid_input_binding(const CbsInputBinding *inputs,
                               size_t input_count) {
    size_t index;
    size_t character;
    for (index = 0; index < input_count; ++index) {
        const char *name = inputs[index].name;
        const char *path = inputs[index].path;
        if (name == NULL || path == NULL || path[0] != '/' ||
            name[0] == '\0' ||
            !((name[0] >= 'A' && name[0] <= 'Z') ||
              (name[0] >= 'a' && name[0] <= 'z') || name[0] == '_'))
            return 0;
        for (character = 1; name[character] != '\0'; ++character)
            if (!((name[character] >= 'A' && name[character] <= 'Z') ||
                  (name[character] >= 'a' && name[character] <= 'z') ||
                  (name[character] >= '0' && name[character] <= '9') ||
                  name[character] == '_'))
                return 0;
        for (character = 0; character < index; ++character)
            if (strcmp(inputs[character].name, name) == 0)
                return 0;
    }
    return 1;
}

static int valid_digest(const char *digest) {
    size_t index;
    if (digest == NULL || strlen(digest) != 64)
        return 0;
    for (index = 0; index < 64; ++index)
        if (!((digest[index] >= '0' && digest[index] <= '9') ||
              (digest[index] >= 'a' && digest[index] <= 'f') ||
              (digest[index] >= 'A' && digest[index] <= 'F')))
            return 0;
    return 1;
}

static int valid_tool_identities(const CbsToolIdentity *identities,
                                 size_t count) {
    size_t index, other;
    if (count != 0 && identities == NULL)
        return 0;
    for (index = 0; index < count; ++index) {
        if (identities[index].name == NULL || identities[index].version == NULL ||
            identities[index].name[0] == '\0' || identities[index].version[0] == '\0' ||
            !valid_digest(identities[index].manifest_digest))
            return 0;
        for (other = 0; other < index; ++other)
            if (strcmp(identities[other].name, identities[index].name) == 0 &&
                strcmp(identities[other].version, identities[index].version) == 0)
                return 0;
    }
    return 1;
}

static int fingerprint_append(unsigned char **buffer, size_t *length,
                              size_t *capacity, const char *name,
                              const char *value) {
    size_t name_length = strlen(name);
    size_t value_length = strlen(value == NULL ? "" : value);
    size_t needed = name_length + value_length + 2;
    unsigned char *grown;
    if (needed > SIZE_MAX - *length)
        return 0;
    needed += *length;
    if (needed > *capacity) {
        size_t next = *capacity == 0 ? 1024 : *capacity;
        while (next < needed) {
            if (next > SIZE_MAX / 2)
                return 0;
            next *= 2;
        }
        grown = realloc(*buffer, next);
        if (grown == NULL)
            return 0;
        *buffer = grown;
        *capacity = next;
    }
    memcpy(*buffer + *length, name, name_length);
    *length += name_length;
    (*buffer)[(*length)++] = '=';
    memcpy(*buffer + *length, value == NULL ? "" : value, value_length);
    *length += value_length;
    (*buffer)[(*length)++] = '\n';
    return 1;
}

static int tool_policy_contains(const CbsNode *tools, const char *value);

static int fingerprint_append_tools(unsigned char **buffer, size_t *length,
                                    size_t *capacity, const CbsNode *node,
                                    const char *command_path,
                                    const CbsNode *tool_policy,
                                    size_t *number) {
    size_t index;
    if (node == NULL)
        return 1;
    if (node->kind == CBS_NODE_RUN && node->value != NULL &&
        (tool_policy == NULL || !tool_policy_contains(tool_policy,
                                                      node->value))) {
        char field[128], digest[65];
        char *resolved;
        if (strchr(node->value, '$') != NULL ||
            (node->value[0] != '/' && strchr(node->value, '/') != NULL))
            return 0;
        resolved = node->value[0] == '/' ? cbs_duplicate(node->value) :
            cbs_resolve_executable(node->value, "/",
                                   command_path == NULL ? CBS_DEFAULT_COMMAND_PATH : command_path);
        if (resolved == NULL || !cbs_digest_file(resolved, digest)) {
            free(resolved);
            return 0;
        }
        if (snprintf(field, sizeof(field), "tool.%zu", (*number)++) >=
                (int)sizeof(field) ||
            !fingerprint_append(buffer, length, capacity, field, digest)) {
            free(resolved);
            return 0;
        }
        free(resolved);
    }
    for (index = 0; index < node->child_count; ++index)
        if (!fingerprint_append_tools(buffer, length, capacity,
                                      node->children[index], command_path,
                                      tool_policy, number))
            return 0;
    return 1;
}

/* Explain the first tool that prevents a stable fingerprint.  This is kept
 * separate from fingerprint_append_tools so packaging can report an
 * unavailable key without turning an otherwise valid build into a failure. */
static int fingerprint_unavailable_reason(const CbsNode *node, char *reason,
                                          size_t reason_size) {
    size_t index;
    if (node == NULL)
        return 0;
    if (node->kind == CBS_NODE_RUN && node->value != NULL &&
        (strchr(node->value, '$') != NULL ||
         (node->value[0] != '/' && strchr(node->value, '/') != NULL))) {
        if (snprintf(reason, reason_size, "dynamic-run:%s", node->value) >=
            (int)reason_size)
            return 0;
        return 1;
    }
    for (index = 0; index < node->child_count; ++index)
        if (fingerprint_unavailable_reason(node->children[index], reason,
                                           reason_size))
            return 1;
    return 0;
}

/* Add a canonical digest of a directory tree.  The root path is deliberately
 * excluded so temporary workspace names do not poison reproducibility.  Search
 * roots are complete material inputs: headers, archives, symlinks, and modes
 * matter just as much as executable and shared-library files. */
static int fingerprint_append_tree(unsigned char **buffer, size_t *length,
                                   size_t *capacity, const char *root,
                                   const char *label, char *reason,
                                   size_t reason_size) {
    CbsManifestEntry *entries = NULL;
    size_t count = 0, index;
    if (root == NULL)
        return 0;
    if (!cbs_manifest_collect_material(root, &entries, &count, reason,
                                       reason_size))
        return 0;
    for (index = 0; index < count; ++index) {
        char field[4096], value[8192];
        const CbsManifestEntry *entry = &entries[index];
        if (snprintf(field, sizeof(field), "%s.%s", label, entry->path) >=
                (int)sizeof(field) ||
            snprintf(value, sizeof(value), "%c|%u|%llu|%s|%s", entry->type,
                     entry->mode, entry->size,
                     entry->digest == NULL ? "" : entry->digest,
                     entry->target == NULL ? "" : entry->target) >=
                (int)sizeof(value) ||
            !fingerprint_append(buffer, length, capacity, field, value)) {
            cbs_manifest_entries_destroy(entries, count);
            return 0;
        }
    }
    cbs_manifest_entries_destroy(entries, count);
    return 1;
}

static int fingerprint_append_tool_identities(
    unsigned char **buffer, size_t *length, size_t *capacity,
    const CbsToolIdentity *identities, size_t count) {
    size_t selected, index;
    const char *last_name = "";
    const char *last_version = "";
    for (selected = 0; selected < count; ++selected) {
        size_t best = SIZE_MAX;
        char field[4096];
        for (index = 0; index < count; ++index) {
            int after = strcmp(identities[index].name, last_name) > 0 ||
                        (strcmp(identities[index].name, last_name) == 0 &&
                         strcmp(identities[index].version, last_version) > 0);
            if (after &&
                (best == SIZE_MAX ||
                 strcmp(identities[index].name, identities[best].name) < 0 ||
                 (strcmp(identities[index].name, identities[best].name) == 0 &&
                  strcmp(identities[index].version, identities[best].version) < 0)))
                best = index;
        }
        if (best == SIZE_MAX ||
            snprintf(field, sizeof(field), "tool_identity.%s@%s",
                     identities[best].name, identities[best].version) >=
                (int)sizeof(field) ||
            !fingerprint_append(buffer, length, capacity, field,
                                identities[best].manifest_digest))
            return 0;
        last_name = identities[best].name;
        last_version = identities[best].version;
    }
    return 1;
}

static const char *declared_compiler(const CbsNode *document);
static const CbsNode *declared_tools(const CbsNode *document);

static int tool_policy_contains(const CbsNode *tools, const char *value) {
    size_t index;
    if (tools == NULL || value == NULL)
        return 0;
    for (index = 0; index < tools->child_count; ++index)
        if (tools->children[index]->kind == CBS_NODE_TOOL &&
            tools->children[index]->value != NULL &&
            strcmp(tools->children[index]->value, value) == 0)
            return 1;
    return 0;
}

/* Fingerprint the stable inputs to a declared tool namespace.  The published
 * wrapper directory is workspace state, so its resolved target identities are
 * recorded instead; this keeps cbs fingerprint and build equivalent. */
static int fingerprint_append_tool_policy(
    unsigned char **buffer, size_t *length, size_t *capacity,
    const CbsNode *document, const char *command_path) {
    const CbsNode *tools = declared_tools(document);
    const char *compiler;
    char *resolved;
    char digest[65];
    size_t index;
    if (tools == NULL)
        return 1;
    compiler = declared_compiler(document);
    if (compiler == NULL)
        return 0;
    resolved = cbs_resolve_executable(
        compiler, "/", command_path == NULL ? CBS_DEFAULT_COMMAND_PATH
                                               : command_path);
    if (resolved == NULL || !cbs_digest_file(resolved, digest)) {
        free(resolved);
        return 0;
    }
    for (index = 0; index < tools->child_count; ++index) {
        char field[4096];
        const CbsNode *tool = tools->children[index];
        if (tool->kind != CBS_NODE_TOOL || tool->value == NULL ||
            snprintf(field, sizeof(field), "tool_policy.%s", tool->value) >=
                (int)sizeof(field) ||
            !fingerprint_append(buffer, length, capacity, field, digest)) {
            free(resolved);
            return 0;
        }
    }
    free(resolved);
    return 1;
}

/* Compute the fingerprint, reporting in `reason` why material could not be
 * observed.  The public entry point below passes NULL: a caller that only
 * wants the key does not have to carry a buffer, and the build path does, so
 * provenance can name the cause instead of a generic string. */
static int build_fingerprint_with_reason(
    const char *recipe, const char *architecture, const char *command_path,
    const char *library_path, const CbsInputBinding *inputs, size_t input_count,
    const CbsFingerprintContext *material_context, char *reason,
    size_t reason_size, char output[65]) {
    FILE *file = NULL;
    long size;
    char *source = NULL;
    size_t length, input, normalized, selected;
    const char *last_input_name = "";
    CbsTokenList tokens = {0};
    CbsNode *document = NULL;
    unsigned char *fingerprint = NULL;
    size_t fingerprint_length = 0, fingerprint_capacity = 0;
    char digest[65];
    int ok = 0;

    if (reason != NULL && reason_size > 0)
        reason[0] = '\0';
    if (recipe == NULL || architecture == NULL || output == NULL ||
        !cbs_command_path_is_valid(command_path == NULL
                                        ? CBS_DEFAULT_COMMAND_PATH
                                        : command_path) ||
        !cbs_library_path_is_valid(library_path == NULL
                                       ? CBS_DEFAULT_LIBRARY_PATH
                                       : library_path) ||
        (input_count != 0 && inputs == NULL) ||
        (inputs != NULL && !valid_input_binding(inputs, input_count)) ||
        (material_context != NULL && material_context->environment_count != 0 &&
         material_context->environment == NULL) ||
        (material_context != NULL &&
         !valid_tool_identities(material_context->tool_identities,
                                material_context->tool_identity_count)))
        return 0;
    file = fopen(recipe, "rb");
    if (file == NULL || fseek(file, 0, SEEK_END) != 0 ||
        (size = ftell(file)) < 0 || fseek(file, 0, SEEK_SET) != 0)
        goto done;
    source = malloc((size_t)size + 1);
    if (source == NULL || fread(source, 1, (size_t)size, file) != (size_t)size)
        goto done;
    source[size] = '\0';
    fclose(file);
    file = NULL;
    for (length = 0, normalized = 0; length < (size_t)size;) {
        if (source[length] == '\r' && length + 1 < (size_t)size &&
            source[length + 1] == '\n')
            ++length;
        source[normalized++] = source[length++];
    }
    source[normalized] = '\0';
    if (!cbs_lex(recipe, source, normalized, &tokens))
        goto done;
    document = cbs_parse(recipe, source, normalized, &tokens);
    if (document == NULL || !cbs_validate(document, recipe, source))
        goto done;
    if (!cbs_digest_text(source, normalized, digest) ||
        !fingerprint_append(&fingerprint, &fingerprint_length,
                            &fingerprint_capacity, "recipe_sha256", digest) ||
        !fingerprint_append(&fingerprint, &fingerprint_length,
                            &fingerprint_capacity, "cbs_version", CBS_VERSION) ||
        !fingerprint_append(&fingerprint, &fingerprint_length,
                            &fingerprint_capacity, "cpdl_version", "1") ||
        !fingerprint_append(&fingerprint, &fingerprint_length,
                            &fingerprint_capacity, "cpdl_contract",
                            CBS_CPDL_CONTRACT) ||
        !fingerprint_append(&fingerprint, &fingerprint_length,
                            &fingerprint_capacity, "cixpkg_version", CBS_CIXPKG_CONTRACT) ||
        !fingerprint_append(&fingerprint, &fingerprint_length,
                            &fingerprint_capacity, "architecture", architecture) ||
        !fingerprint_append(&fingerprint, &fingerprint_length,
                            &fingerprint_capacity, "command_path",
                            command_path == NULL ? CBS_DEFAULT_COMMAND_PATH
                                                 : command_path) ||
        !fingerprint_append(&fingerprint, &fingerprint_length,
                            &fingerprint_capacity, "library_path",
                            library_path == NULL ? CBS_DEFAULT_LIBRARY_PATH
                                                 : library_path))
        goto done;
    if (material_context != NULL) {
        const char *paths[3] = {material_context->firmware_root,
                                material_context->finalize_path, NULL};
        const char *names[] = {"firmware_root", "finalizer",
                               "tool_directory"};
        size_t material_count = 3;
        size_t material;
        if (declared_tools(document) == NULL)
            paths[2] = material_context->tool_directory;
        for (material = 0; material < material_count; ++material) {
            char digest_field[96], material_digest[65];
            struct stat status;
            if (paths[material] == NULL)
                continue;
            /* Only the finalizer may be something other than a path: an
             * embedder callback has none, and binding that one ran is the
             * material fact.  A firmware or tool root that cannot be observed
             * must be reported below, not quietly recorded as a string. */
            if (strcmp(names[material], "finalizer") == 0 &&
                paths[material][0] != '/') {
                if (!fingerprint_append(&fingerprint, &fingerprint_length,
                                        &fingerprint_capacity, names[material],
                                        paths[material]))
                    goto done;
                continue;
            }
            if (stat(paths[material], &status) != 0) {
                /* Name the material that could not be observed.  A finalizer
                 * supplied as an embedder callback has no path, so this is
                 * also how an opaque finalizer is reported rather than
                 * silently collapsing into a generic reason. */
                if (reason != NULL && reason_size > 0)
                    snprintf(reason, reason_size, "%s unobservable: %s: %s",
                             names[material], paths[material],
                             strerror(errno));
                goto done;
            }
            if (S_ISDIR(status.st_mode)) {
                if (!fingerprint_append_tree(
                        &fingerprint, &fingerprint_length, &fingerprint_capacity,
                        paths[material], names[material], reason, reason_size))
                    goto done;
                continue;
            }
            if (!fingerprint_append(&fingerprint, &fingerprint_length,
                                    &fingerprint_capacity, names[material],
                                    paths[material]) ||
                !S_ISREG(status.st_mode) ||
                !cbs_digest_file(paths[material], material_digest))
                goto done;
            {
                snprintf(digest_field, sizeof(digest_field), "%s_sha256",
                         names[material]);
                if (!fingerprint_append(&fingerprint, &fingerprint_length,
                                        &fingerprint_capacity, digest_field,
                                        material_digest))
                    goto done;
            }
        }
        if (!fingerprint_append_tool_policy(
                &fingerprint, &fingerprint_length, &fingerprint_capacity,
                document, command_path)) {
            goto done;
        }
        if (material_context->tool_identity_count != 0) {
            if (!fingerprint_append_tool_identities(
                    &fingerprint, &fingerprint_length, &fingerprint_capacity,
                    material_context->tool_identities,
                    material_context->tool_identity_count))
                goto done;
        }
        if (declared_tools(document) == NULL ||
            material_context->tool_identity_count != 0) {
        if (!fingerprint_append(&fingerprint, &fingerprint_length,
                                &fingerprint_capacity, "prune.strip_debug",
                                material_context->prune_strip_debug ? "1" : "0") ||
            !fingerprint_append(&fingerprint, &fingerprint_length,
                                &fingerprint_capacity, "prune.drop_static_archives",
                                material_context->prune_drop_static_archives ? "1" : "0") ||
            !fingerprint_append(&fingerprint, &fingerprint_length,
                                &fingerprint_capacity, "prune.drop_libtool_archives",
                                material_context->prune_drop_libtool_archives ? "1" : "0"))
            goto done;
        {
            const char *last_environment = "";
            for (selected = 0;
                 selected < material_context->environment_count; ++selected) {
            size_t selected_input = SIZE_MAX;
            size_t candidate;
            for (candidate = 0; candidate < material_context->environment_count;
                 ++candidate)
                if (material_context->environment[candidate].name != NULL &&
                    strcmp(material_context->environment[candidate].name,
                           last_environment) > 0 &&
                    (selected_input == SIZE_MAX ||
                     strcmp(material_context->environment[candidate].name,
                            material_context->environment[selected_input].name) < 0))
                    selected_input = candidate;
            if (selected_input == SIZE_MAX ||
                !fingerprint_append(&fingerprint, &fingerprint_length,
                                    &fingerprint_capacity,
                                    material_context->environment[selected_input].name,
                                    material_context->environment[selected_input].secret
                                        ? "<secret>"
                                        : material_context->environment[selected_input].value))
                goto done;
            last_environment = material_context->environment[selected_input].name;
            }
        }
        }
    }
    if (material_context == NULL &&
        !fingerprint_append_tool_policy(
            &fingerprint, &fingerprint_length, &fingerprint_capacity, document,
            command_path))
        goto done;
    selected = 0;
    if (material_context == NULL || material_context->tool_identity_count == 0)
        if (!fingerprint_append_tools(&fingerprint, &fingerprint_length,
                                      &fingerprint_capacity, document,
                                      command_path, declared_tools(document),
                                      &selected))
        {
            goto done;
        }
    for (selected = 0; selected < input_count; ++selected) {
        input = SIZE_MAX;
        for (size_t candidate = 0; candidate < input_count; ++candidate)
            if (strcmp(inputs[candidate].name, last_input_name) > 0 &&
                (input == SIZE_MAX ||
                 strcmp(inputs[candidate].name, inputs[input].name) < 0))
                input = candidate;
        if (input == SIZE_MAX)
            goto done;
        last_input_name = inputs[input].name;
        char input_digest[65];
        char field[256];
        if (!cbs_digest_file(inputs[input].path, input_digest) ||
            snprintf(field, sizeof(field), "input.%s", inputs[input].name) >=
                (int)sizeof(field) ||
            !fingerprint_append(&fingerprint, &fingerprint_length,
                                &fingerprint_capacity, field, input_digest))
            goto done;
    }
    ok = cbs_digest_text((const char *)fingerprint, fingerprint_length, output);
done:
    if (file != NULL)
        fclose(file);
    free(source);
    cbs_node_destroy(document);
    cbs_token_list_destroy(&tokens);
    free(fingerprint);
    return ok;
}

int cbs_build_fingerprint_with_context(
    const char *recipe, const char *architecture, const char *command_path,
    const char *library_path, const CbsInputBinding *inputs, size_t input_count,
    const CbsFingerprintContext *material_context, char output[65]) {
    return build_fingerprint_with_reason(recipe, architecture, command_path,
                                         library_path, inputs, input_count,
                                         material_context, NULL, 0, output);
}

int cbs_build_fingerprint(const char *recipe, const char *architecture,
                          const char *command_path, const char *library_path,
                          const CbsInputBinding *inputs, size_t input_count,
                          char output[65]) {
    return cbs_build_fingerprint_with_context(
        recipe, architecture, command_path, library_path, inputs, input_count,
        NULL, output);
}

/* Select the compiler dependency that applies to the build pipeline. */
static const char *declared_compiler(const CbsNode *document) {
    const CbsNode *package;
    size_t i, j, k;
    if (document == NULL || document->child_count != 1)
        return NULL;
    package = document->children[0];
    for (i = 0; i < package->child_count; ++i) {
        const CbsNode *requires = package->children[i];
        if (requires->kind != CBS_NODE_REQUIRES)
            continue;
        for (j = 0; j < requires->child_count; ++j) {
            const CbsNode *group = requires->children[j];
            for (k = 0; k < group->child_count; ++k) {
                const CbsNode *dependency = group->children[k];
                if (strcmp(dependency->name, "compiler") == 0)
                    return dependency->value;
            }
        }
    }
    return NULL;
}

static const CbsNode *declared_tools(const CbsNode *document) {
    const CbsNode *package;
    size_t index;
    if (document == NULL || document->child_count != 1)
        return NULL;
    package = document->children[0];
    for (index = 0; index < package->child_count; ++index)
        if (package->children[index]->kind == CBS_NODE_TOOLS)
            return package->children[index];
    return NULL;
}

/* Resolve and publish CBS-owned tool entries before any phase runs. */
static int materialize_tools(const CbsNode *tools,
                             CbsExecutionContext *context, char *path,
                             size_t path_size) {
    char tool_directory[4096];
    char **targets = NULL;
    struct stat status;
    size_t index;
    int published = 0;
    int result = 0;
    if (tools == NULL)
        return 1;
    if (context->build == NULL || stat(context->build, &status) != 0 ||
        !S_ISDIR(status.st_mode) ||
        snprintf(path, path_size, "%s/.cbs-tools", context->build) >=
            (int)path_size)
        return 0;
    if (snprintf(tool_directory, sizeof(tool_directory), "%s", path) >=
        (int)sizeof(tool_directory))
        return 0;
    targets = calloc(tools->child_count, sizeof(*targets));
    if (targets == NULL)
        return 0;

    /* Resolve every target before creating the published directory.  A
     * failed declaration must not leave a partially usable tool namespace. */
    for (index = 0; index < tools->child_count; ++index) {
        const CbsNode *tool = tools->children[index];
        const char *target_name = context->compiler;
        if (tool->kind != CBS_NODE_TOOL || tool->value == NULL ||
            strcmp(tool->name, "compiler") != 0 || tool->second_flag != 1 ||
            target_name == NULL)
            goto done;
        if (!cbs_command_path_is_valid(context->command_path))
            goto done;
        targets[index] = cbs_resolve_executable(
            target_name, context->working_directory, context->command_path);
        if (targets[index] == NULL)
            goto done;
    }
    if (mkdir(path, 0755) != 0 && errno != EEXIST)
        goto done;
    for (index = 0; index < tools->child_count; ++index) {
        const CbsNode *tool = tools->children[index];
        char link_path[4096];
        if (snprintf(link_path, sizeof(link_path), "%s/%s", path,
                     tool->value) >= (int)sizeof(link_path))
            goto done;
        unlink(link_path);
        if (symlink(targets[index], link_path) != 0)
            goto done;
        published = 1;
    }
    if (published && snprintf(path + strlen(path), path_size - strlen(path),
                              ":%s", context->command_path) >=
                         (int)(path_size - strlen(path)))
        goto done;
    context->tool_directory = cbs_duplicate(tool_directory);
    if (result == 0 && context->tool_directory != NULL)
        context->tool_target = cbs_duplicate(targets[0]);
    result = context->tool_directory != NULL &&
             (context->tool_target != NULL || tools->child_count == 0);
done:
    if (targets != NULL) {
        for (index = 0; index < tools->child_count; ++index)
            free(targets[index]);
        free(targets);
    }
    return result;
}

static void pipeline_error(const char *recipe, const char *source,
                           CbsLocation location, const char *step,
                           const char *detail);

/* The crates the recipe's locks pin (ADR-0041), as a set of sources that are
 * fetched, verified and recorded like declared ones.  The lists own the names
 * and checksums the set points into. */
typedef struct {
    CbsSourceSet set;
    CbsLockList *lists;
    size_t list_count;
} LockState;

static void lock_state_destroy(LockState *state) {
    size_t index;
    cbs_source_set_destroy(&state->set);
    for (index = 0; index < state->list_count; ++index)
        cbs_lock_list_destroy(&state->lists[index]);
    free(state->lists);
    memset(state, 0, sizeof(*state));
}

/* Make DIRECTORY and the parents it lacks, each private to the builder. */
static int make_path(const char *directory) {
    char path[4096];
    size_t index;

    if (snprintf(path, sizeof(path), "%s", directory) >= (int)sizeof(path))
        return 0;
    for (index = 1; path[index] != '\0'; ++index) {
        if (path[index] != '/')
            continue;
        path[index] = '\0';
        if (mkdir(path, 0700) != 0 && errno != EEXIST)
            return 0;
        path[index] = '/';
    }
    return mkdir(path, 0700) == 0 || errno == EEXIST;
}

/* Read each declared lock out of its verified source, fetch what it pins by
 * checksum as declared sources are fetched, and, unless a resume keeps the
 * tree, unpack each crate into place and write the cargo configuration.  The
 * build has no network: a crate that is neither cached nor handed in fails
 * here, naming it. */
static int lock_state_prepare(LockState *state, const CbsNode *document,
                              const CbsSourceSet *sources,
                              const char *cache, const char *workspace,
                              const char *build, int resume,
                              const CbsFetchService *service,
                              const char *recipe, const char *text,
                              const CbsExecutionContext *context) {
    const CbsNode *package = document->children[0];
    const char *version = NULL;
    char scratch[4096], error[1024];
    size_t item, total = 0, lock_count = 0, lock_index = 0, entry, filled = 0;
    const CbsNode **locks;

    memset(state, 0, sizeof(*state));
    for (item = 0; item < package->child_count; ++item) {
        if (package->children[item]->kind == CBS_NODE_LOCK)
            ++lock_count;
        else if (package->children[item]->kind == CBS_NODE_VERSION)
            version = package->children[item]->value;
    }
    if (lock_count == 0)
        return 1;
    snprintf(scratch, sizeof(scratch), "%s/tmp", workspace);
    state->lists = cbs_allocate(lock_count * sizeof(*state->lists));
    locks = cbs_allocate(lock_count * sizeof(*locks));
    for (item = 0; item < package->child_count; ++item) {
        const CbsNode *lock = package->children[item];
        const CbsSource *held = NULL;
        char member[4096];
        size_t each;
        if (lock->kind != CBS_NODE_LOCK)
            continue;
        for (each = 0; each < sources->count; ++each)
            if (strcmp(sources->items[each].name,
                       cbs_lock_property(lock, "source")) == 0)
                held = &sources->items[each];
        error[0] = '\0';
        if (held == NULL || held->verified_path == NULL || version == NULL ||
            !cbs_lock_member(lock, package->value, version, member,
                             sizeof(member))) {
            pipeline_error(recipe, text, lock->location, "lock",
                           "the lock's source or file cannot be resolved");
            goto failure;
        }
        if (!cbs_lock_read_archive(held->verified_path, member, scratch,
                                   &state->lists[lock_index], error,
                                   sizeof(error), recipe, text,
                                   lock->location)) {
            pipeline_error(recipe, text, lock->location, "lock", error);
            goto failure;
        }
        total += state->lists[lock_index].count;
        locks[lock_index++] = lock;
        state->list_count = lock_index;
    }
    state->set.items = cbs_allocate((total + 1) * sizeof(*state->set.items));
    state->set.count = total;
    for (item = 0; item < lock_index; ++item)
        for (entry = 0; entry < state->lists[item].count; ++entry) {
            CbsLockEntry *crate = &state->lists[item].entries[entry];
            CbsSource *source = &state->set.items[filled++];
            memset(source, 0, sizeof(*source));
            source->kind = "lock";
            source->name = crate->name;
            source->url_count = 2;
            source->urls = cbs_allocate(2 * sizeof(*source->urls));
            source->urls[0] = crate->urls[0];
            source->urls[1] = crate->urls[1];
            source->sha256 = crate->checksum;
        }
    if (total > 0 &&
        !cbs_sources_verify_with_events(&state->set, cache, service, recipe,
                                        text, locks[0]->location, context))
        goto failure;
    filled = 0;
    for (item = 0; !resume && item < lock_index; ++item) {
        const char *relative = cbs_lock_into_relative(locks[item]);
        char into[4096];
        if (snprintf(into, sizeof(into), "%s/%s", build, relative) >=
                (int)sizeof(into) ||
            !make_path(into)) {
            pipeline_error(recipe, text, locks[item]->location, "lock",
                           "cannot make the vendor directory");
            goto failure;
        }
        for (entry = 0; entry < state->lists[item].count; ++entry) {
            const CbsSource *source = &state->set.items[filled++];
            error[0] = '\0';
            if (!cbs_lock_unpack_crate(&state->lists[item].entries[entry],
                                       source->verified_path, into, scratch,
                                       error, sizeof(error), recipe, text,
                                       locks[item]->location)) {
                pipeline_error(recipe, text, locks[item]->location, "lock",
                               error);
                goto failure;
            }
        }
        if (!cbs_lock_write_config(into, error, sizeof(error))) {
            pipeline_error(recipe, text, locks[item]->location, "lock", error);
            goto failure;
        }
    }
    free(locks);
    return 1;
failure:
    free(locks);
    return 0;
}

/* Append provenance facts to the canonical manifest before it is packaged. */
static int append_provenance(const char *manifest, const char *recipe,
                             const char *recipe_text, const CbsSourceSet *sources,
                             const CbsSourceSet *lock_sources,
                             const CbsNode *document,
                             const CbsExecutionContext *context,
                             const char *finalize_path,
                             const CbsPrunePolicy *prune_policy,
                             const char *fingerprint,
                             int fingerprint_available,
                             const char *material_reason, const char *abi) {
    FILE *file;
    char digest[65];
    char fingerprint_reason[256];
    size_t index;

    if (!cbs_digest_text(recipe_text, strlen(recipe_text), digest))
        return 0;

    (void)prune_policy;
    fingerprint_reason[0] = '\0';
    if (!fingerprint_available)
        fingerprint_unavailable_reason(document, fingerprint_reason,
                                       sizeof(fingerprint_reason));
    /* Name what could not be observed.  A bare
     * `fingerprint-material-unavailable` told an operator nothing, which is
     * how a search path holding one escaping symlink went unnoticed. */
    if (!fingerprint_available && fingerprint_reason[0] == '\0' &&
        material_reason != NULL &&
        strcmp(material_reason, "finalizer-unidentified") == 0)
        snprintf(fingerprint_reason, sizeof(fingerprint_reason),
                 "finalizer-unidentified");
    if (!fingerprint_available && fingerprint_reason[0] == '\0' &&
        material_reason != NULL && material_reason[0] != '\0')
        snprintf(fingerprint_reason, sizeof(fingerprint_reason),
                 "material-unreadable:%s", material_reason);
    if (!fingerprint_available && fingerprint_reason[0] == '\0')
        snprintf(fingerprint_reason, sizeof(fingerprint_reason),
                 "fingerprint-material-unavailable");
    file = fopen(manifest, "ab");
    if (file == NULL)
        return 0;
    if (!cbs_manifest_line(file, "recipe %s", recipe) ||
        !cbs_manifest_line(file, "recipe_sha256 %s", digest) ||
        (fingerprint_available
             ? cbs_manifest_line(file, "build_fingerprint %s", fingerprint)
             : cbs_manifest_line(file, "build_fingerprint unavailable")) ==
            0 ||
        (!fingerprint_available && fingerprint_reason[0] != '\0' &&
         !cbs_manifest_line(file, "build_fingerprint_reason %s",
                            fingerprint_reason)) ||
        (finalize_path != NULL &&
         !cbs_manifest_line(file, "finalizer %s", finalize_path)) ||
        (abi != NULL && !cbs_manifest_line(file, "abi %s", abi)) ||
        !cbs_manifest_line(file, "cbs_version %s", CBS_VERSION) ||
        !cbs_manifest_line(file, "architecture %s", context->arch) ||
        !cbs_manifest_line(file, "toolchain %s",
                           context->compiler == NULL ? "none"
                                                     : context->compiler))
        goto failure;
    if (context->tool_policy != NULL) {
        if (context->tool_target != NULL &&
            !cbs_manifest_line(file, "tool_policy_target compiler %s",
                               context->tool_target))
            goto failure;
        for (index = 0; index < context->tool_policy->child_count; ++index) {
            const CbsNode *tool = context->tool_policy->children[index];
            if (!cbs_manifest_line(file, "tool_policy %s alias %s",
                                   tool->name, tool->value))
                goto failure;
        }
    }
    for (index = 0; index < sources->count; ++index) {
        const CbsSource *source = &sources->items[index];
        if (source->url_count == 0 ||
            !cbs_manifest_line(file, "source %s %s %s", source->name,
                               source->urls[0], source->sha256))
            goto failure;
    }
    /* ADR-0041: every crate a lock resolved, beside the declared sources. */
    for (index = 0; index < lock_sources->count; ++index) {
        const CbsSource *source = &lock_sources->items[index];
        if (!cbs_manifest_line(file, "lock-source %s %s sha256:%s",
                               source->name, source->urls[0], source->sha256))
            goto failure;
    }
    return fclose(file) == 0;
failure:
    fclose(file);
    return 0;
}

/* Return the artifact format selected by the immutable recipe revision. */
static const char *declared_format(const CbsNode *document) {
    const CbsNode *package;
    size_t index;
    if (document == NULL || document->child_count != 1)
        return NULL;
    package = document->children[0];
    for (index = 0; index < package->child_count; ++index)
        if (package->children[index]->kind == CBS_NODE_FORMAT)
            return package->children[index]->value;
    return NULL;
}

static const char *declared_license(const CbsNode *document) {
    const CbsNode *package;
    size_t index;
    if (document == NULL || document->child_count != 1)
        return NULL;
    package = document->children[0];
    for (index = 0; index < package->child_count; ++index)
        if (package->children[index]->kind == CBS_NODE_LICENSE)
            return package->children[index]->value;
    return NULL;
}

static const char *declared_abi(const CbsNode *document) {
    const CbsNode *package;
    size_t index;
    if (document == NULL || document->child_count != 1)
        return NULL;
    package = document->children[0];
    for (index = 0; index < package->child_count; ++index)
        if (package->children[index]->kind == CBS_NODE_ABI)
            return package->children[index]->value;
    return NULL;
}

/* One output the build will emit: the main package first, then each declared
 * `output` in source order (ADR-0038). */
typedef struct {
    CbsOutputSpec spec;
    CbsOutputSelector *selectors;
    char *manifest_path;
    char *artifact_path;
    char *identity;
    /* The ABI this output offers, or NULL.  Its own, never inherited from the
     * package: an output with none reports none, as its license does. */
    const char *abi;
    int written;
} PipelineOutput;

static void destroy_pipeline_outputs(PipelineOutput *outputs, size_t count) {
    size_t index;
    for (index = 0; index < count; ++index) {
        free(outputs[index].selectors);
        free(outputs[index].manifest_path);
        free(outputs[index].artifact_path);
        free(outputs[index].identity);
    }
    free(outputs);
}

/* Collect the outputs a document declares, main first.  `directory` is set
 * when the caller asked for canonical filenames; otherwise `single_path` names
 * the one artifact and there must be exactly one output. */
static PipelineOutput *build_pipeline_outputs(
    const CbsNode *document, const CbsPackageIdentity *identity,
    const char *dest, const char *directory, const char *single_path,
    size_t *count_out, CbsOutputSpec **specs_out) {
    const CbsNode *package;
    PipelineOutput *outputs;
    size_t capacity = 1;
    size_t count = 0;
    size_t index;

    if (document == NULL || document->child_count != 1)
        return NULL;
    package = document->children[0];
    for (index = 0; index < package->child_count; ++index)
        if (package->children[index]->kind == CBS_NODE_OUTPUT)
            ++capacity;
    outputs = cbs_allocate(capacity * sizeof(*outputs));
    memset(outputs, 0, capacity * sizeof(*outputs));

    for (index = 0; index <= package->child_count; ++index) {
        const CbsNode *node = NULL;
        PipelineOutput *out;
        CbsPackageIdentity output_identity = *identity;
        const CbsNode *files = NULL;
        size_t child;

        if (index == 0) {
            /* The main output: the package itself, claiming the remainder. */
        } else {
            node = package->children[index - 1];
            if (node->kind != CBS_NODE_OUTPUT)
                continue;
        }
        out = &outputs[count];
        out->spec.is_main = node == NULL;
        out->spec.name = node == NULL ? identity->name : node->value;
        output_identity.name = out->spec.name;
        out->identity = cbs_identity_string(&output_identity);
        out->spec.license = NULL;
        out->abi = NULL;
        if (node == NULL) {
            out->spec.license = declared_license(document);
            out->abi = declared_abi(document);
        } else
            for (child = 0; child < node->child_count; ++child) {
                if (node->children[child]->kind == CBS_NODE_LICENSE)
                    out->spec.license = node->children[child]->value;
                else if (node->children[child]->kind == CBS_NODE_ABI)
                    out->abi = node->children[child]->value;
                else if (node->children[child]->kind == CBS_NODE_FILES)
                    files = node->children[child];
            }
        if (files != NULL && files->child_count > 0) {
            out->selectors =
                cbs_allocate(files->child_count * sizeof(*out->selectors));
            for (child = 0; child < files->child_count; ++child) {
                out->selectors[child].pattern = files->children[child]->value;
                out->selectors[child].glob = files->children[child]->flag;
            }
            out->spec.selectors = out->selectors;
            out->spec.selector_count = files->child_count;
        }
        {
            char path[4096];
            snprintf(path, sizeof(path), "%s/.cbs-manifest-%s", dest,
                     out->spec.name);
            out->manifest_path = cbs_duplicate(path);
            out->spec.manifest_path = out->manifest_path;
            if (directory != NULL) {
                char *filename = cbs_identity_artifact_filename(
                    &output_identity);
                snprintf(path, sizeof(path), "%s/%s", directory,
                         filename == NULL ? out->spec.name : filename);
                free(filename);
                out->artifact_path = cbs_duplicate(path);
            } else if (single_path != NULL) {
                out->artifact_path = cbs_duplicate(single_path);
            }
        }
        ++count;
    }
    /* The partition takes a contiguous CbsOutputSpec array.  Handing it
     * &outputs[0].spec would stride by sizeof(PipelineOutput) and read past
     * the first element. */
    if (specs_out != NULL) {
        CbsOutputSpec *specs =
            cbs_allocate((count == 0 ? 1 : count) * sizeof(*specs));
        for (index = 0; index < count; ++index)
            specs[index] = outputs[index].spec;
        *specs_out = specs;
    }
    *count_out = count;
    return outputs;
}


/* Resolve explicit privileged-file declarations once against the staged
 * destination. The manifest checker then performs exact path and mode tests. */
static int collect_privileged_allowances(
    const CbsNode *document, const CbsExecutionContext *context,
    CbsPrivilegedAllowance **allowances_out, size_t *count_out) {
    const CbsNode *package;
    CbsPrivilegedAllowance *allowances = NULL;
    size_t count = 0, index, capacity = 0;

    if (document == NULL || document->child_count != 1 ||
        context == NULL || context->dest == NULL || allowances_out == NULL ||
        count_out == NULL)
        return 0;
    package = document->children[0];
    for (index = 0; index < package->child_count; ++index) {
        const CbsNode *item = package->children[index];
        char *resolved;
        const char *relative;
        char *end;
        unsigned long mode;
        size_t prior;
        if (item->kind != CBS_NODE_PRIVILEGED)
            continue;
        resolved = cbs_resolve_confined_path(item->value, context);
        if (resolved == NULL ||
            strncmp(resolved, context->dest, strlen(context->dest)) != 0 ||
            resolved[strlen(context->dest)] != '/') {
            free(resolved);
            goto failure;
        }
        relative = resolved + strlen(context->dest) + 1;
        mode = strtoul(item->second_value, &end, 8);
        if (*end != '\0' || relative[0] == '\0') {
            free(resolved);
            goto failure;
        }
        for (prior = 0; prior < count; ++prior)
            if (strcmp(allowances[prior].path, relative) == 0) {
                free(resolved);
                goto failure;
            }
        if (count == capacity) {
            size_t next = capacity == 0 ? 4 : capacity * 2;
            CbsPrivilegedAllowance *grown = realloc(
                allowances, next * sizeof(*grown));
            if (grown == NULL) {
                free(resolved);
                goto failure;
            }
            allowances = grown;
            capacity = next;
        }
        allowances[count].path = cbs_duplicate(relative);
        allowances[count].mode = (unsigned)(mode & 07777);
        ++count;
        free(resolved);
    }
    *allowances_out = allowances;
    *count_out = count;
    return 1;

failure:
    for (index = 0; index < count; ++index)
        free((char *)allowances[index].path);
    free(allowances);
    return 0;
}

static void destroy_privileged_allowances(CbsPrivilegedAllowance *allowances,
                                          size_t count) {
    size_t index;
    for (index = 0; index < count; ++index)
        free((char *)allowances[index].path);
    free(allowances);
}

/* Report a high-level pipeline rejection that has no parser diagnostic. */
/* Compose an absolute workspace root.
 *
 * Confinement compares every resolved recipe path against the build roots, and
 * `safe_root` refuses a root that is not absolute.  A caller is not required to
 * pass an absolute `--staged`, and nothing in the CLI says it must be, so a
 * relative one is resolved once here.  Leaving it relative made every confined
 * operation fail with a confinement error naming a path that was inside the
 * roots all along (issue #284).  Symbolic links are deliberately not resolved:
 * `safe_root` already refuses a symlinked root, so realpath() would only change
 * which message a caller sees. */
static int absolute_workspace(const char *workspace, char *out, size_t size) {
    char working[4096];

    if (workspace == NULL || workspace[0] == '\0')
        return 0;
    if (workspace[0] == '/')
        return snprintf(out, size, "%s", workspace) < (int)size;
    if (getcwd(working, sizeof(working)) == NULL)
        return 0;
    return snprintf(out, size, "%s/%s", working, workspace) < (int)size;
}

static void pipeline_error(const char *recipe, const char *source,
                           CbsLocation location, const char *step,
                           const char *detail) {
    char message[768];
    snprintf(message, sizeof(message), "%s: %s", step, detail);
    cbs_diagnostic(recipe, source, location, "error", "CPDL-E4001",
                   CBS_DIAG_RUNTIME, message);
}

/* Report a staged-tree or packaging-policy refusal separately from a phase
 * process failure so callers can route the two classes independently. */
static void pipeline_manifest_error(const char *recipe, const char *source,
                                    CbsLocation location, const char *step,
                                    const char *detail) {
    char message[768];
    snprintf(message, sizeof(message), "%s: %s", step, detail);
    cbs_diagnostic(recipe, source, location, "error", "CPDL-E4007",
                   CBS_DIAG_RUNTIME, message);
}

/* The workspace's own record of the run that prepared it (#329): the digest of
 * every declared source and of every phase's tokens.  A resumed build may only
 * skip what a recipe still says the same way, so it is compared line by line
 * against this.  Tokens, not text, so comments and layout are no change. */
#define PROGRESS_FILE "progress"

/* The digest of one phase's tokens, from its keyword to its closing brace. */
static int phase_digest(const CbsTokenList *tokens, const CbsNode *phase,
                        char digest[65]) {
    size_t index = 0, length = 0, capacity = 1024;
    int depth = 0, ok = 0;
    char *buffer = malloc(capacity);
    while (buffer != NULL && index < tokens->count &&
           tokens->items[index].location.offset != phase->location.offset)
        ++index;
    for (; buffer != NULL && index < tokens->count; ++index) {
        const CbsToken *token = &tokens->items[index];
        size_t need = strlen(token->text) + 32;
        if (length + need > capacity) {
            char *grown;
            while (length + need > capacity)
                capacity *= 2;
            grown = realloc(buffer, capacity);
            if (grown == NULL) {
                free(buffer);
                buffer = NULL;
                break;
            }
            buffer = grown;
        }
        length += (size_t)snprintf(buffer + length, capacity - length,
                                   "%d:%zu:%s\n", (int)token->kind,
                                   strlen(token->text), token->text);
        if (token->kind == CBS_TOKEN_LBRACE)
            ++depth;
        if (token->kind == CBS_TOKEN_RBRACE && --depth == 0) {
            ok = cbs_digest_text(buffer, length, digest);
            break;
        }
    }
    free(buffer);
    return ok;
}

/* The record's lines for the sources and the phases: all of them, or with
 * FROM_PHASE set only the phases that run before it, because the others are
 * what a resumed build runs and may be what the new recipe fixes. */
static char *progress_text(const CbsTokenList *tokens,
                           const CbsBuildPlan *plan,
                           const CbsSourceSet *sources,
                           const char *from_phase) {
    size_t index, length = 0, capacity;
    char *text, digest[65];
    capacity = 512 * (sources->count + plan->count + 1);
    text = malloc(capacity);
    if (text == NULL)
        return NULL;
    text[0] = '\0';
    for (index = 0; index < sources->count; ++index)
        length += (size_t)snprintf(text + length, capacity - length,
                                   "source %s %s\n",
                                   sources->items[index].name,
                                   sources->items[index].sha256);
    for (index = 0; index < plan->count; ++index) {
        const CbsNode *phase = plan->phases[index];
        if (from_phase != NULL &&
            !cbs_plan_phase_precedes(plan, phase, from_phase))
            continue;
        if (!phase_digest(tokens, phase, digest)) {
            free(text);
            return NULL;
        }
        length += (size_t)snprintf(text + length, capacity - length,
                                   "phase %s %s\n", phase->name, digest);
    }
    return text;
}

/* Whether LINE, LENGTH bytes without its newline, is a whole line of RECORD. */
static int record_has_line(const char *record, const char *line,
                           size_t length) {
    const char *at = record;
    while (*at != '\0') {
        const char *end = strchr(at, '\n');
        if (end == NULL)
            break;
        if ((size_t)(end - at) == length && strncmp(at, line, length) == 0)
            return 1;
        at = end + 1;
    }
    return 0;
}

/* Record what this run is made from, so a later resume can be checked. */
static int progress_write(const char *workspace, const CbsTokenList *tokens,
                          const CbsBuildPlan *plan,
                          const CbsSourceSet *sources) {
    char path[4200], *text = progress_text(tokens, plan, sources, NULL);
    FILE *f;
    int ok;
    if (text == NULL)
        return 0;
    snprintf(path, sizeof(path), "%s/" PROGRESS_FILE, workspace);
    f = fopen(path, "wb");
    ok = f != NULL && fputs(text, f) >= 0;
    if (f != NULL && fclose(f) != 0)
        ok = 0;
    free(text);
    return ok;
}

/* Refuse a resume the workspace's record does not support, saying which line
 * differs.  Returns 1 when every source and every earlier phase matches. */
static int progress_verify(const char *workspace, const CbsTokenList *tokens,
                           const CbsBuildPlan *plan,
                           const CbsSourceSet *sources, const char *from_phase,
                           char *refusal, size_t size) {
    char path[4200], *record = NULL, *wanted, *line, *end;
    size_t count = 0, recorded = 0, n = 0;
    FILE *f;
    const char *at;
    int ok = 1;
    snprintf(path, sizeof(path), "%s/" PROGRESS_FILE, workspace);
    f = fopen(path, "rb");
    if (f != NULL && fseek(f, 0, SEEK_END) == 0 &&
        (n = (size_t)ftell(f)) < (1u << 24) && fseek(f, 0, SEEK_SET) == 0 &&
        (record = malloc(n + 1)) != NULL && fread(record, 1, n, f) == n)
        record[n] = '\0';
    else {
        free(record);
        record = NULL;
    }
    if (f != NULL)
        fclose(f);
    if (record == NULL) {
        snprintf(refusal, size,
                 "the workspace has no record of the run that made it");
        return 0;
    }
    wanted = progress_text(tokens, plan, sources, from_phase);
    if (wanted == NULL) {
        free(record);
        snprintf(refusal, size, "cannot digest the recipe's phases");
        return 0;
    }
    for (at = record; (at = strstr(at, "source ")) != NULL; ++at)
        if (at == record || at[-1] == '\n')
            ++recorded;
    for (line = wanted; ok && *line != '\0'; line = end + 1) {
        int is_source = strncmp(line, "source ", 7) == 0;
        end = strchr(line, '\n');
        if (!record_has_line(record, line, (size_t)(end - line))) {
            *end = '\0';
            if (is_source)
                snprintf(refusal, size,
                         "a source differs from the one the workspace was "
                         "made from (%s)", line + 7);
            else
                snprintf(refusal, size,
                         "a phase before `%s` differs from the run that made "
                         "the workspace", from_phase);
            ok = 0;
        } else if (is_source)
            ++count;
    }
    if (ok && count != recorded) {
        snprintf(refusal, size,
                 "the recipe declares %zu sources, the workspace was made "
                 "from %zu", count, recorded);
        ok = 0;
    }
    free(wanted);
    free(record);
    return ok;
}

static int node_uses_firmware(const CbsNode *node) {
    size_t index;
    if ((node->value != NULL &&
         (strstr(node->value, "${firmware}") != NULL ||
          strcmp(node->value, "$firmware") == 0)) ||
        (node->name != NULL && strstr(node->name, "${firmware}") != NULL) ||
        (node->second_value != NULL &&
         strstr(node->second_value, "${firmware}") != NULL))
        return 1;
    for (index = 0; index < node->child_count; ++index)
        if (node_uses_firmware(node->children[index]))
            return 1;
    return 0;
}
/* Compress a standalone file using the CIXPKG zstd settings. */
int cbs_cixpkg_compress(const char *input, const char *output) {
    FILE *in = fopen(input, "rb"), *out;
    long n;
    void *src, *dst;
    size_t bound, written;
    if (!in || fseek(in, 0, SEEK_END) || (n = ftell(in)) < 0 ||
        fseek(in, 0, SEEK_SET)) {
        if (in)
            fclose(in);
        return 0;
    }
    src = malloc((size_t)n);
    if (!src || fread(src, 1, (size_t)n, in) != (size_t)n) {
        free(src);
        fclose(in);
        return 0;
    }
    fclose(in);
    bound = ZSTD_compressBound((size_t)n);
    dst = malloc(bound);
    if (!dst) {
        free(src);
        return 0;
    }
    written = ZSTD_compress(dst, bound, src, (size_t)n, 19);
    free(src);
    if (ZSTD_isError(written)) {
        free(dst);
        return 0;
    }
    out = fopen(output, "wb");
    if (!out || fwrite(dst, 1, written, out) != written || fclose(out) != 0) {
        if (out)
            fclose(out);
        free(dst);
        return 0;
    }
    free(dst);
    return 1;
}

/* Decompress one bounded zstd frame into a file. */
int cbs_cixpkg_decompress(const char *input, const char *output) {
    FILE *in = fopen(input, "rb"), *out;
    long n;
    void *src, *dst;
    unsigned long long size;
    size_t written;
    if (!in || fseek(in, 0, SEEK_END) || (n = ftell(in)) < 0 ||
        fseek(in, 0, SEEK_SET)) {
        if (in)
            fclose(in);
        return 0;
    }
    src = malloc((size_t)n);
    if (!src || fread(src, 1, (size_t)n, in) != (size_t)n) {
        free(src);
        if (in)
            fclose(in);
        return 0;
    }
    fclose(in);
    size = ZSTD_getFrameContentSize(src, (size_t)n);
    if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN ||
        size > 1024ULL * 1024ULL * 1024ULL) {
        free(src);
        return 0;
    }
    dst = malloc((size_t)size + 1);
    if (!dst) {
        free(src);
        return 0;
    }
    written = ZSTD_decompress(dst, (size_t)size, src, (size_t)n);
    free(src);
    if (ZSTD_isError(written) || written != (size_t)size) {
        free(dst);
        return 0;
    }
    out = fopen(output, "wb");
    if (!out || fwrite(dst, 1, written, out) != written || fclose(out) != 0) {
        if (out)
            fclose(out);
        free(dst);
        return 0;
    }
    free(dst);
    return 1;
}

/* Apply a mode and atomically rename one staged file. */
int cbs_install_atomic(const char *staged, const char *destination,
                       unsigned mode) {
    if (staged == NULL || destination == NULL || chmod(staged, mode) != 0)
        return 0;
    return rename(staged, destination) == 0;
}
/* Compare two files byte by byte without loading either whole file. */
int cbs_compare_files(const char *left, const char *right) {
    FILE *a = fopen(left, "rb"), *b = fopen(right, "rb");
    int x, y;
    if (!a || !b) {
        if (a)
            fclose(a);
        if (b)
            fclose(b);
        return 0;
    }
    do {
        x = fgetc(a);
        y = fgetc(b);
        if (x != y) {
            fclose(a);
            fclose(b);
            return 0;
        }
    } while (x != EOF);
    fclose(a);
    fclose(b);
    return 1;
}

/* Validate a recipe and package an already staged tree. */
/* Append the declared ABI to a manifest the legacy path wrote without it.  The
 * build pipeline writes the same line through append_provenance; this keeps the
 * two entry points from producing artifacts that disagree about one recipe. */
static int append_abi_line(const char *manifest, const char *abi) {
    FILE *file;
    int ok;

    if (abi == NULL)
        return 1;
    file = fopen(manifest, "ab");
    if (file == NULL)
        return 0;
    ok = cbs_manifest_line(file, "abi %s", abi);
    return fclose(file) == 0 && ok;
}

int cbs_build_package(const char *recipe, const char *staged_root,
                      const char *package_path) {
    FILE *f;
    long n;
    char *text;
    size_t length;
    CbsTokenList tokens = {0};
    CbsNode *document;
    char manifest[4096] = {0};
    CbsExecutionContext policy_context;
    CbsPrivilegedAllowance *allowances = NULL;
    size_t allowance_count = 0;
    int ok;
    if (!recipe || !staged_root || !package_path)
        return 0;
    f = fopen(recipe, "rb");
    if (!f || fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET)) {
        if (f)
            fclose(f);
        return 0;
    }
    text = malloc((size_t)n + 1);
    if (!text || fread(text, 1, (size_t)n, f) != (size_t)n) {
        free(text);
        fclose(f);
        return 0;
    }
    fclose(f);
    text[n] = '\0';
    length = (size_t)n;
    ok = cbs_lex(recipe, text, length, &tokens);
    document = ok ? cbs_parse(recipe, text, length, &tokens) : NULL;
    ok = document != NULL && cbs_validate(document, recipe, text) &&
         strcmp(declared_format(document), "cixpkg") == 0;
    memset(&policy_context, 0, sizeof(policy_context));
    policy_context.recipe_path = recipe;
    policy_context.recipe_source = text;
    policy_context.src = staged_root;
    policy_context.build = staged_root;
    policy_context.dest = staged_root;
    policy_context.working_directory = staged_root;
    if (ok)
        ok = collect_privileged_allowances(document, &policy_context,
                                           &allowances, &allowance_count);
    snprintf(manifest, sizeof(manifest), "%s/.cbs-manifest", staged_root);
    if (ok)
        ok = cbs_manifest_write_with_license_policy_error(
            staged_root, manifest, declared_license(document), allowances,
            allowance_count, NULL, 0);
    if (ok)
        ok = append_abi_line(manifest, declared_abi(document));
    if (ok)
        ok = cbs_cixpkg_write_tree(manifest, staged_root, package_path, "cbs");
    if (manifest[0] != '\0')
        unlink(manifest);
    if (document)
        cbs_node_destroy(document);
    cbs_token_list_destroy(&tokens);
    destroy_privileged_allowances(allowances, allowance_count);
    free(text);
    return ok;
}

/* Package a caller-assembled tree without inventing a second CIXPKG writer. */
static int valid_staged_identity(const CbsPackageIdentity *identity,
                                 const char *license) {
    const unsigned char *cursor;
    if (identity == NULL || identity->name == NULL ||
        identity->version == NULL || identity->architecture == NULL ||
        identity->release <= 0 || identity->name[0] == '\0' ||
        identity->version[0] == '\0' || identity->architecture[0] == '\0' ||
        (license != NULL && strpbrk(license, "\r\n") != NULL))
        return 0;
    cursor = (const unsigned char *)identity->name;
    if (!islower(*cursor) && !isdigit(*cursor))
        return 0;
    while (*++cursor != '\0')
        if (!(islower(*cursor) || isdigit(*cursor) || *cursor == '+' ||
              *cursor == '.' || *cursor == '-'))
            return 0;
    cursor = (const unsigned char *)identity->version;
    while (*cursor != '\0') {
        if (*cursor == '/' || isspace(*cursor))
            return 0;
        ++cursor;
    }
    cursor = (const unsigned char *)identity->architecture;
    if (strcmp((const char *)cursor, "any") == 0 ||
        !(islower(*cursor) || isdigit(*cursor)))
        return 0;
    while (*++cursor != '\0')
        if (!(islower(*cursor) || isdigit(*cursor) || *cursor == '_'))
            return 0;
    return 1;
}

int cbs_package_staged_tree(const char *staged_root,
                            const CbsPackageIdentity *identity,
                            const char *license, const char *package_path) {
    char manifest[4096] = {0};
    char *identity_text = NULL;
    FILE *metadata = NULL;
    struct stat status;
    int ok = 0;

    if (staged_root == NULL || !valid_staged_identity(identity, license) ||
        lstat(staged_root, &status) != 0 || !S_ISDIR(status.st_mode) ||
        S_ISLNK(status.st_mode) || package_path == NULL ||
        package_path[0] == '\0')
        return 0;
    identity_text = cbs_identity_string(identity);
    if (identity_text == NULL ||
        snprintf(manifest, sizeof(manifest), "%s/.cbs-manifest",
                 staged_root) >= (int)sizeof(manifest))
        goto done;
    if (!cbs_manifest_write_with_license_error(staged_root, manifest, license,
                                               NULL, 0))
        goto done;
    metadata = fopen(manifest, "ab");
    if (metadata == NULL ||
        !cbs_manifest_line(metadata, "cbs_version %s", CBS_VERSION) ||
        !cbs_manifest_line(metadata, "architecture %s",
                           identity->architecture) ||
        !cbs_manifest_line(metadata, "identity %s", identity_text) ||
        !cbs_manifest_line(metadata, "staged_tree 1") ||
        fclose(metadata) != 0) {
        if (metadata != NULL)
            fclose(metadata);
        metadata = NULL;
        goto done;
    }
    metadata = NULL;
    ok = cbs_cixpkg_write_tree(manifest, staged_root, package_path,
                               identity_text);
done:
    if (metadata != NULL)
        fclose(metadata);
    if (manifest[0] != '\0')
        unlink(manifest);
    free(identity_text);
    return ok;
}

/* Execute a recipe, apply policy, and write its standalone artifact. */
/* The pipeline.  `output_directory` writes one canonically named artifact per
 * output; `package_path` names a single artifact and is refused when the
 * recipe declares several (ADR-0038).  Exactly one of the two is given. */
/* One declared `verbatim file`: its path under the staged root and the digest
 * of its bytes after the recipe's last phase (ADR-0040). */
typedef struct {
    const char *relative;
    char absolute[4096];
    char digest[65];
} VerbatimFile;

/* Record the digest of every declared `verbatim file`, which must by now be one
 * staged regular file: a missing path, a directory and a symlink are each a
 * declaration that describes nothing, refused as an unmatched `privileged`
 * declaration is (#318).  `error` names the path from the recipe itself. */
static int verbatim_snapshot(const CbsNode *document, const char *dest,
                             VerbatimFile **files_out, size_t *count_out,
                             char *error, size_t error_size) {
    const CbsNode *package;
    VerbatimFile *files = NULL;
    size_t count = 0, index;
    struct stat status;

    *files_out = NULL;
    *count_out = 0;
    if (document == NULL || document->child_count != 1)
        return 1;
    package = document->children[0];
    for (index = 0; index < package->child_count; ++index) {
        const CbsNode *item = package->children[index];
        const char *relative;
        VerbatimFile *entry;
        if (item->kind != CBS_NODE_VERBATIM)
            continue;
        relative = cbs_verbatim_relative_path(item);
        files = realloc(files, (count + 1) * sizeof(*files));
        if (relative == NULL || files == NULL) {
            snprintf(error, error_size, "a verbatim declaration cannot be read");
            free(files);
            return 0;
        }
        entry = &files[count++];
        entry->relative = relative;
        if (snprintf(entry->absolute, sizeof(entry->absolute), "%s/%s", dest,
                     relative) >= (int)sizeof(entry->absolute) ||
            lstat(entry->absolute, &status) != 0 || !S_ISREG(status.st_mode)) {
            snprintf(error, error_size,
                     "verbatim file %s is not a staged regular file", relative);
            free(files);
            return 0;
        }
        if (!cbs_digest_file(entry->absolute, entry->digest)) {
            snprintf(error, error_size, "verbatim file %s cannot be read",
                     relative);
            free(files);
            return 0;
        }
    }
    *files_out = files;
    *count_out = count;
    return 1;
}

/* Confirm every declared file still has the bytes the last phase left it, after
 * `stage`, which is the composer's finalize or CBS's own prune.  The comparison
 * does not know what either does, only that the file must not have changed. */
static int verbatim_unchanged(const VerbatimFile *files, size_t count,
                              const char *stage, char *error,
                              size_t error_size) {
    size_t index;
    struct stat status;
    char digest[65];

    for (index = 0; index < count; ++index) {
        if (lstat(files[index].absolute, &status) != 0 ||
            !S_ISREG(status.st_mode)) {
            snprintf(error, error_size, "verbatim file %s was removed by %s",
                     files[index].relative, stage);
            return 0;
        }
        if (!cbs_digest_file(files[index].absolute, digest) ||
            strcmp(digest, files[index].digest) != 0) {
            snprintf(error, error_size,
                     "verbatim file %s was changed by %s after the recipe's "
                     "last phase",
                     files[index].relative, stage);
            return 0;
        }
    }
    return 1;
}

static int run_build_pipeline(
    const char *recipe, const char *workspace, const char *package_path,
    const char *output_directory,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *finalize_identity,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path,
    const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    const CbsToolIdentity *tool_identities, size_t tool_identity_count,
    CbsBuildEventSink event_sink, void *event_sink_user,
    char build_fingerprint[65], long jobs, long address_space_mb,
    const char *from_phase) {
    FILE *f;
    long n;
    char *text;
    CbsTokenList tokens = {0};
    CbsNode *document;
    CbsSourceSet sources = {0};
    LockState lock_state = {{0}, NULL, 0};
    CbsBuildPlan plan;
    CbsPackageIdentity identity;
    CbsExecutionContext context;
    char build_id[64];
    CbsManifestEntry *entries = NULL;
    size_t entry_count = 0;
    CbsPrivilegedAllowance *allowances = NULL;
    size_t allowance_count = 0;
    VerbatimFile *verbatim = NULL;
    size_t verbatim_count = 0;
    const char **verbatim_skip = NULL;
    char absolute_root[4096];
    char src[4096], build[4096], dest[4096], cache[4096], manifest[4096],
        manifest_error[512], *package_identity = NULL;
    char tool_command_path[8192];
    char fingerprint[65];
    CbsFingerprintContext fingerprint_context;
    int fingerprint_available = 0;
    char material_reason[256] = {0};
    unsigned flags = 0;
    int ok;
    if (!recipe || !workspace || !architecture ||
        (command_path != NULL && !cbs_command_path_is_valid(command_path)) ||
        (library_path != NULL && !cbs_library_path_is_valid(library_path)) ||
        (input_count != 0 && inputs == NULL) ||
        (inputs != NULL && !valid_input_binding(inputs, input_count)) ||
        !valid_tool_identities(tool_identities, tool_identity_count))
        return 0;
    f = fopen(recipe, "rb");
    if (!f || fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET)) {
        if (f)
            fclose(f);
        return 0;
    }
    text = malloc((size_t)n + 1);
    if (!text || fread(text, 1, (size_t)n, f) != (size_t)n) {
        free(text);
        if (f)
            fclose(f);
        return 0;
    }
    fclose(f);
    text[n] = '\0';
    ok = cbs_lex(recipe, text, (size_t)n, &tokens);
    document = ok ? cbs_parse(recipe, text, (size_t)n, &tokens) : NULL;
    ok = document != NULL && cbs_validate(document, recipe, text);
    if (ok && firmware_root == NULL && node_uses_firmware(document)) {
        pipeline_error(recipe, text, document->location, "firmware root",
                       "recipe uses ${firmware}, but no firmware root was supplied");
        ok = 0;
    }
    if (ok && strcmp(declared_format(document), "cixpkg") != 0) {
        pipeline_error(recipe, text, document->location, "format",
                       "standalone builds require cixpkg");
        ok = 0;
    }
    if (ok && !cbs_build_plan(document, &plan)) {
        pipeline_error(recipe, text, document->location, "build plan",
                       "recipe has no executable phase plan");
        ok = 0;
    }
    /* A phase the recipe does not declare is a mistake in the request, and
     * refusing it here costs nothing, before any source is fetched. */
    if (ok && from_phase != NULL && !cbs_plan_has_phase(&plan, from_phase)) {
        char detail[256];
        snprintf(detail, sizeof(detail),
                 "recipe declares no phase named `%s` to resume from",
                 from_phase);
        pipeline_error(recipe, text, document->location, "resume", detail);
        ok = 0;
    }
    if (ok && !absolute_workspace(workspace, absolute_root,
                                  sizeof(absolute_root))) {
        pipeline_error(recipe, text, document->location, "workspace",
                       "cannot resolve the workspace to an absolute path");
        ok = 0;
    }
    if (ok)
        workspace = absolute_root;
    if (ok && !cbs_workspace_prepare(workspace)) {
        char detail[512];
        snprintf(detail, sizeof(detail), "cannot prepare %s: %s", workspace,
                 strerror(errno));
        pipeline_error(recipe, text, document->location, "workspace", detail);
        ok = 0;
    }
    if (ok && !cbs_sources_from_document(document, &sources)) {
        pipeline_error(recipe, text, document->location, "sources",
                       "cannot construct source set");
        ok = 0;
    }
    /* A resume is only as good as the workspace it continues, so the earlier
     * phases and the sources must be the ones that made it. */
    if (ok && from_phase != NULL) {
        char refusal[512];
        if (!progress_verify(workspace, &tokens, &plan, &sources, from_phase,
                             refusal, sizeof(refusal))) {
            pipeline_error(recipe, text, document->location, "resume",
                           refusal);
            ok = 0;
        }
    }
    snprintf(src, sizeof(src), "%s/src", workspace);
    snprintf(build, sizeof(build), "%s/build", workspace);
    snprintf(dest, sizeof(dest), "%s/dest", workspace);
    snprintf(cache, sizeof(cache), "%s/cache", workspace);
    if (cache_directory != NULL)
        snprintf(cache, sizeof(cache), "%s", cache_directory);
    memset(&context, 0, sizeof(context));
    memset(&fingerprint_context, 0, sizeof(fingerprint_context));
    if (build_fingerprint != NULL)
        build_fingerprint[0] = '\0';
    snprintf(build_id, sizeof(build_id), "%ld-%ld", (long)time(NULL),
             (long)getpid());
    context.recipe_path = recipe;
    context.recipe_source = text;
    context.event_sink = event_sink;
    context.event_sink_user = event_sink_user;
    /* One counter for the build.  Phases and `cd` blocks execute in copies of
     * this context, so the pointer -- not the value -- is what they share. */
    context.sequence_counter = &context.event_sequence;
    context.build_id = build_id;
    context.log_directory = getenv("CBS_LOG_DIR");
    /* A resumed build keeps the tree the earlier run extracted: extracting
     * again over it is refused (CPDL-E6001, CPDL-E4006), so the sources are
     * only fetched and verified, which still binds `${source.NAME}`. */
    if (ok && sources.count > 0 && from_phase != NULL)
        ok = cbs_sources_verify_with_events(
            &sources, cache, fetch_service, recipe, text, document->location,
            &context);
    else if (ok && sources.count > 0)
        ok = cbs_prepare_sources_with_events(
            &sources, cache, src, fetch_service, recipe, text,
            document->location, &context);
    /* ADR-0041: what the declared locks pin, read from the verified sources. */
    if (ok && !lock_state_prepare(&lock_state, document, &sources, cache,
                                  workspace, build, from_phase != NULL,
                                  fetch_service, recipe, text, &context))
        ok = 0;
    /* Recorded once the tree is extracted, so a run that failed before that
     * leaves the record of the run that made the tree. */
    if (ok && from_phase == NULL &&
        !progress_write(workspace, &tokens, &plan, &sources)) {
        pipeline_error(recipe, text, document->location, "workspace",
                       "cannot record the run for a later resume");
        ok = 0;
    }
    if (ok) {
        if (!cbs_identity_from_document(document, architecture, &identity)) {
            pipeline_error(recipe, text, document->location, "identity",
                           "cannot derive package identity");
            ok = 0;
        } else {
            package_identity = cbs_identity_string(&identity);
            context.name = identity.name;
            context.version = identity.version;
            context.release = identity.release;
            context.arch = identity.architecture;
            context.compiler = declared_compiler(document);
            context.src = src;
            context.build = build;
            context.dest = dest;
            context.firmware_root = firmware_root;
            context.inputs = inputs;
            context.input_count = input_count;
            context.tool_identities = tool_identities;
            context.tool_identity_count = tool_identity_count;
            /* Concurrency is the composer's to say, else what the CPU budget
             * allows (ADR-0001: `$jobs` is policy CBS chooses).  It is not a
             * build input: nothing derived from the host may reach the
             * fingerprint, the manifest or `explain`, or one recipe would
             * produce different artifacts on different machines. */
            context.jobs = cbs_effective_jobs(
                jobs > 0 ? jobs : cbs_detect_cpu_budget(NULL), 0, 0);
            /* A resource ceiling is the composer's policy and not a build
             * input, like ${jobs}: it is not in the fingerprint. */
            context.limits.address_space_mb = address_space_mb;
            context.working_directory = build;
            context.command_path = command_path == NULL
                                       ? CBS_DEFAULT_COMMAND_PATH
                                       : command_path;
            context.library_path = library_path == NULL
                                       ? CBS_DEFAULT_LIBRARY_PATH
                                       : library_path;
            context.tool_policy = declared_tools(document);
            if (!collect_privileged_allowances(document, &context,
                                               &allowances,
                                               &allowance_count)) {
                pipeline_error(recipe, text, document->location,
                               "privileged policy",
                               "cannot resolve privileged file declaration");
                ok = 0;
            }
            if (!materialize_tools(context.tool_policy, &context,
                                   tool_command_path,
                                   sizeof(tool_command_path))) {
                pipeline_error(recipe, text, document->location, "tools",
                               "cannot resolve or materialize tool policy");
                ok = 0;
            } else if (context.tool_policy != NULL &&
                       context.tool_directory != NULL) {
                context.command_path = tool_command_path;
            }
            if (ok)
                ok = cbs_sources_apply_execution_context(&sources, &context);
            if (!ok)
                pipeline_error(recipe, text, document->location, "sources",
                               "cannot apply verified source bindings");
            if (ok && !cbs_emit_build_event(&context, "build-begin", NULL,
                                            NULL, NULL, 0, 0, 0, 0))
                ok = 0;
            if (ok && !cbs_execute_plan_from(&plan, &context, from_phase))
                ok = 0;
        }
    }
    /* ADR-0040: what a declared file holds after the last phase is what must
     * reach the artifact, so it is measured here and compared again after each
     * step that may rewrite the staged tree. */
    if (ok && !verbatim_snapshot(document, dest, &verbatim, &verbatim_count,
                                 manifest_error, sizeof(manifest_error))) {
        pipeline_manifest_error(recipe, text, document->location, "verbatim",
                                manifest_error);
        ok = 0;
    }
    if (ok && finalize != NULL) {
        ok = finalize(dest, user);
        if (ok)
            flags = 1;
        else
            pipeline_error(recipe, text, document->location, "finalize",
                           "finalization policy rejected the staged tree");
        if (ok && !verbatim_unchanged(verbatim, verbatim_count, "finalize",
                                      manifest_error, sizeof(manifest_error))) {
            pipeline_manifest_error(recipe, text, document->location,
                                    "finalize", manifest_error);
            ok = 0;
        }
    }
    if (ok && prune_policy != NULL) {
        size_t skip_index;
        verbatim_skip = verbatim_count == 0
                            ? NULL
                            : malloc(verbatim_count * sizeof(*verbatim_skip));
        for (skip_index = 0; verbatim_skip != NULL && skip_index < verbatim_count;
             ++skip_index)
            verbatim_skip[skip_index] = verbatim[skip_index].relative;
        if ((verbatim_count != 0 && verbatim_skip == NULL) ||
            !cbs_prune_staged_tree_except(dest, prune_policy, &context,
                                          verbatim_skip, verbatim_count)) {
            pipeline_error(recipe, text, document->location, "prune",
                           "prune policy rejected the staged tree");
            ok = 0;
        } else if (!verbatim_unchanged(verbatim, verbatim_count, "prune",
                                       manifest_error, sizeof(manifest_error))) {
            pipeline_manifest_error(recipe, text, document->location, "prune",
                                    manifest_error);
            ok = 0;
        }
    }
    if (ok) {
        fingerprint_context.firmware_root = context.firmware_root;
        fingerprint_context.finalize_path =
            finalize == NULL ? NULL : finalize_identity;
        fingerprint_context.tool_directory = context.tool_directory;
        fingerprint_context.environment = context.environment;
        fingerprint_context.environment_count = context.environment_count;
        fingerprint_context.tool_identities = context.tool_identities;
        fingerprint_context.tool_identity_count = context.tool_identity_count;
        if (prune_policy != NULL) {
            fingerprint_context.prune_strip_debug = prune_policy->strip_debug;
            fingerprint_context.prune_drop_static_archives =
                prune_policy->drop_static_archives;
            fingerprint_context.prune_drop_libtool_archives =
                prune_policy->drop_libtool_archives;
        }
        fingerprint_available = build_fingerprint_with_reason(
            recipe, context.arch,
            command_path == NULL ? CBS_DEFAULT_COMMAND_PATH : command_path,
            library_path == NULL ? CBS_DEFAULT_LIBRARY_PATH : library_path,
            context.inputs, context.input_count, &fingerprint_context,
            material_reason, sizeof(material_reason), fingerprint);
        /* A finalizer CBS cannot name is a material input missing from the
         * key.  Binding "a finalizer ran" would make the key look complete
         * when it is not, which is what ADR-0038 6 refused for the report, so
         * refuse the key and say why.  A process-level finalizer is always
         * identifiable -- `main.c` digests the command it resolved -- so this
         * reaches only an embedder that supplies a callback and declares
         * nothing for it. */
        if (finalize != NULL && finalize_identity == NULL) {
            fingerprint_available = 0;
            snprintf(material_reason, sizeof(material_reason),
                     "finalizer-unidentified");
        }
    }
    if (build_fingerprint != NULL && fingerprint_available)
        memcpy(build_fingerprint, fingerprint, sizeof(fingerprint));
    if (ok && (package_path != NULL || output_directory != NULL)) {
        size_t output_count = 0;
        size_t output_index;
        CbsOutputSpec *output_specs = NULL;
        PipelineOutput *outputs = build_pipeline_outputs(
            document, &identity, dest, output_directory, package_path,
            &output_count, &output_specs);
        if (outputs == NULL || output_count == 0) {
            pipeline_error(recipe, text, document->location, "package output",
                           "cannot determine the outputs to emit");
            ok = 0;
        }
        /* One path cannot name several artifacts.  Refusing is the whole
         * reason --output-dir exists (ADR-0038). */
        if (ok && output_directory == NULL && output_count > 1) {
            pipeline_error(recipe, text, document->location, "package output",
                           "recipe declares several outputs; use --output-dir");
            ok = 0;
        }
        if (ok)
            ok = cbs_manifest_write_outputs(
                dest, output_specs, output_count, allowances,
                allowance_count, manifest_error, sizeof(manifest_error));
        if (!ok && outputs != NULL)
            pipeline_manifest_error(
                recipe, text, document->location, "manifest",
                manifest_error[0] != '\0'
                    ? manifest_error
                    : "cannot write staged-tree manifests");
        /* Every artifact carries the same provenance, because there was one
         * build action; only identity and the license line differ. */
        for (output_index = 0; ok && output_index < output_count;
             ++output_index) {
            PipelineOutput *out = &outputs[output_index];
            struct stat manifest_status;
            if (lstat(out->manifest_path, &manifest_status) != 0)
                continue; /* main with nothing left over: not emitted */
            errno = 0;
            if (!append_provenance(out->manifest_path, recipe, text, &sources,
                                   &lock_state.set, document, &context,
                                   finalize == NULL ? NULL : finalize_identity,
                                   prune_policy, fingerprint,
                                   fingerprint_available, material_reason,
                                   out->abi)) {
                pipeline_error(recipe, text, document->location, "provenance",
                               errno == EINVAL
                                   ? "a recorded value contains a line break"
                                   : "cannot append build provenance");
                ok = 0;
            }
        }
        if (ok) {
            ok = cbs_manifest_collect_with_policy_error(
                dest, &entries, &entry_count, allowances, allowance_count,
                manifest_error, sizeof(manifest_error));
            if (!ok)
                pipeline_manifest_error(
                    recipe, text, document->location, "manifest",
                    manifest_error[0] != '\0'
                        ? manifest_error
                        : "cannot collect staged-tree entries");
        }
        if (ok) {
            size_t index;
            context.current_tree_files = (unsigned long long)entry_count;
            context.current_tree_bytes = 0;
            for (index = 0; index < entry_count; ++index)
                context.current_tree_bytes += entries[index].size;
        }
        for (output_index = 0; ok && output_index < output_count;
             ++output_index) {
            PipelineOutput *out = &outputs[output_index];
            struct stat artifact;
            if (lstat(out->manifest_path, &artifact) != 0)
                continue;
            if (!cbs_cixpkg_write_tree_with_flags_error(
                    out->manifest_path, dest, out->artifact_path,
                    out->identity, flags, manifest_error,
                    sizeof(manifest_error))) {
                /* A refusal the writer can name is a packaging-policy refusal,
                 * like an unsafe mode, and is reported as one; anything else
                 * is still a failure to write. */
                if (manifest_error[0] != '\0')
                    pipeline_manifest_error(recipe, text, document->location,
                                            "package output", manifest_error);
                else
                    pipeline_error(recipe, text, document->location,
                                   "package output",
                                   "cannot write CIXPKG output");
                ok = 0;
                break;
            }
            out->written = 1;
            if (stat(out->artifact_path, &artifact) != 0) {
                pipeline_error(recipe, text, document->location,
                               "package output", "cannot stat CIXPKG output");
                ok = 0;
                break;
            }
            context.current_artifact_bytes =
                (unsigned long long)artifact.st_size;
            if (!cbs_emit_build_event(&context, "artifact-finalized", NULL,
                                      out->artifact_path, out->identity, 0, 0,
                                      0, 0)) {
                ok = 0;
                break;
            }
        }
        /* All outputs or none: a half-written set would leave a repository
         * holding artifacts for a build that failed. */
        if (!ok)
            for (output_index = 0; output_index < output_count; ++output_index)
                if (outputs[output_index].written)
                    unlink(outputs[output_index].artifact_path);
        for (output_index = 0; output_index < output_count; ++output_index)
            unlink(outputs[output_index].manifest_path);
        free(output_specs);
        destroy_pipeline_outputs(outputs, output_count);
    }
    if (context.event_sink != NULL && context.name != NULL)
        cbs_emit_build_event(&context, "build-end", NULL, NULL,
                             ok ? NULL : "build failed", ok ? 0 : 1, 0, 0,
                             0);
    free(package_identity);
    cbs_manifest_entries_destroy(entries, entry_count);
    cbs_source_set_destroy(&sources);
    lock_state_destroy(&lock_state);
    if (document)
        cbs_node_destroy(document);
    free(verbatim_skip);
    free(verbatim);
    destroy_privileged_allowances(allowances, allowance_count);
    cbs_token_list_destroy(&tokens);
    free(text);
    return ok;
}

int cbs_build_standalone_with_events_policy_path_inputs_tool_identities_result(
    const char *recipe, const char *workspace, const char *package_path,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    const CbsToolIdentity *tool_identities, size_t tool_identity_count,
    CbsBuildEventSink event_sink, void *event_sink_user,
    char build_fingerprint[65]) {
    return run_build_pipeline(
        recipe, workspace, package_path, NULL, architecture, fetch_service,
        cache_directory, finalize, user, NULL, firmware_root, prune_policy,
        command_path, library_path, inputs, input_count, tool_identities,
        tool_identity_count, event_sink, event_sink_user, build_fingerprint, 0, 0,
        NULL);
}

/* The entry point above plus `finalize_identity`: what the composer's
 * finalizer *is*, so the key tells two finalizers apart (#303).  An absolute
 * path is digested; any other string is bound verbatim, which is how an
 * in-process callback declares itself.  NULL with a finalizer present refuses
 * the key rather than binding a marker. */
int cbs_build_standalone_with_finalizer(
    const char *recipe, const char *workspace, const char *package_path,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *finalize_identity,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    const CbsToolIdentity *tool_identities, size_t tool_identity_count,
    CbsBuildEventSink event_sink, void *event_sink_user,
    char build_fingerprint[65]) {
    return run_build_pipeline(
        recipe, workspace, package_path, NULL, architecture, fetch_service,
        cache_directory, finalize, user, finalize_identity, firmware_root,
        prune_policy, command_path, library_path, inputs, input_count,
        tool_identities, tool_identity_count, event_sink, event_sink_user,
        build_fingerprint, 0, 0, NULL);
}

/* The finalizer entry point plus `jobs` (#320); see cbs_public.h. */
int cbs_build_standalone_with_jobs(
    const char *recipe, const char *workspace, const char *package_path,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *finalize_identity,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    const CbsToolIdentity *tool_identities, size_t tool_identity_count,
    CbsBuildEventSink event_sink, void *event_sink_user,
    char build_fingerprint[65], long jobs) {
    return run_build_pipeline(
        recipe, workspace, package_path, NULL, architecture, fetch_service,
        cache_directory, finalize, user, finalize_identity, firmware_root,
        prune_policy, command_path, library_path, inputs, input_count,
        tool_identities, tool_identity_count, event_sink, event_sink_user,
        build_fingerprint, jobs, 0, NULL);
}

/* The outputs entry point plus `jobs` (#320); see cbs_public.h. */
int cbs_build_standalone_outputs_with_jobs(
    const char *recipe, const char *workspace, const char *output_directory,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *finalize_identity,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    const CbsToolIdentity *tool_identities, size_t tool_identity_count,
    CbsBuildEventSink event_sink, void *event_sink_user,
    char build_fingerprint[65], long jobs) {
    return run_build_pipeline(
        recipe, workspace, NULL, output_directory, architecture, fetch_service,
        cache_directory, finalize, user, finalize_identity, firmware_root,
        prune_policy, command_path, library_path, inputs, input_count,
        tool_identities, tool_identity_count, event_sink, event_sink_user,
        build_fingerprint, jobs, 0, NULL);
}

/* The jobs entry point plus an address-space ceiling (#324); see cbs_public.h. */
int cbs_build_standalone_with_limits(
    const char *recipe, const char *workspace, const char *package_path,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *finalize_identity,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    const CbsToolIdentity *tool_identities, size_t tool_identity_count,
    CbsBuildEventSink event_sink, void *event_sink_user,
    char build_fingerprint[65], long jobs, long address_space_mb) {
    return run_build_pipeline(
        recipe, workspace, package_path, NULL, architecture, fetch_service,
        cache_directory, finalize, user, finalize_identity, firmware_root,
        prune_policy, command_path, library_path, inputs, input_count,
        tool_identities, tool_identity_count, event_sink, event_sink_user,
        build_fingerprint, jobs, address_space_mb, NULL);
}

/* The outputs entry point plus the same two values (#324). */
int cbs_build_standalone_outputs_with_limits(
    const char *recipe, const char *workspace, const char *output_directory,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *finalize_identity,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    const CbsToolIdentity *tool_identities, size_t tool_identity_count,
    CbsBuildEventSink event_sink, void *event_sink_user,
    char build_fingerprint[65], long jobs, long address_space_mb) {
    return run_build_pipeline(
        recipe, workspace, NULL, output_directory, architecture, fetch_service,
        cache_directory, finalize, user, finalize_identity, firmware_root,
        prune_policy, command_path, library_path, inputs, input_count,
        tool_identities, tool_identity_count, event_sink, event_sink_user,
        build_fingerprint, jobs, address_space_mb, NULL);
}

/* The limits entry points plus `from_phase` (#329).  Exactly one of
 * `package_path` and `output_directory` is non-NULL, as in the two entry
 * points it generalises; see cbs_public.h. */
int cbs_build_standalone_from_phase(
    const char *recipe, const char *workspace, const char *package_path,
    const char *output_directory, const char *architecture,
    const CbsFetchService *fetch_service, const char *cache_directory,
    CbsFinalizePolicy finalize, void *user, const char *finalize_identity,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    const CbsToolIdentity *tool_identities, size_t tool_identity_count,
    CbsBuildEventSink event_sink, void *event_sink_user,
    char build_fingerprint[65], long jobs, long address_space_mb,
    const char *from_phase) {
    return run_build_pipeline(
        recipe, workspace, package_path, output_directory, architecture,
        fetch_service, cache_directory, finalize, user, finalize_identity,
        firmware_root, prune_policy, command_path, library_path, inputs,
        input_count, tool_identities, tool_identity_count, event_sink,
        event_sink_user, build_fingerprint, jobs, address_space_mb,
        from_phase);
}

int cbs_build_standalone_outputs(
    const char *recipe, const char *workspace, const char *output_directory,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    const CbsToolIdentity *tool_identities, size_t tool_identity_count,
    CbsBuildEventSink event_sink, void *event_sink_user,
    char build_fingerprint[65]) {
    return run_build_pipeline(
        recipe, workspace, NULL, output_directory, architecture, fetch_service,
        cache_directory, finalize, user, NULL, firmware_root, prune_policy,
        command_path, library_path, inputs, input_count, tool_identities,
        tool_identity_count, event_sink, event_sink_user, build_fingerprint, 0, 0,
        NULL);
}

/* `cbs_build_standalone_outputs` plus the finalizer identity (#303). */
int cbs_build_standalone_outputs_with_finalizer(
    const char *recipe, const char *workspace, const char *output_directory,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *finalize_identity,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    const CbsToolIdentity *tool_identities, size_t tool_identity_count,
    CbsBuildEventSink event_sink, void *event_sink_user,
    char build_fingerprint[65]) {
    return run_build_pipeline(
        recipe, workspace, NULL, output_directory, architecture, fetch_service,
        cache_directory, finalize, user, finalize_identity, firmware_root,
        prune_policy, command_path, library_path, inputs, input_count,
        tool_identities, tool_identity_count, event_sink, event_sink_user,
        build_fingerprint, 0, 0, NULL);
}

int cbs_build_standalone_with_events_policy_path_inputs_tool_identities(
    const char *recipe, const char *workspace, const char *package_path,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    const CbsToolIdentity *tool_identities, size_t tool_identity_count,
    CbsBuildEventSink event_sink, void *event_sink_user) {
    return cbs_build_standalone_with_events_policy_path_inputs_tool_identities_result(
        recipe, workspace, package_path, architecture, fetch_service,
        cache_directory, finalize, user, firmware_root, prune_policy,
        command_path, library_path, inputs, input_count, tool_identities,
        tool_identity_count, event_sink, event_sink_user, NULL);
}

int cbs_build_standalone_with_events_policy_path_inputs(
    const char *recipe, const char *workspace, const char *package_path,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    const CbsInputBinding *inputs, size_t input_count,
    CbsBuildEventSink event_sink, void *event_sink_user) {
    return cbs_build_standalone_with_events_policy_path_inputs_tool_identities(
        recipe, workspace, package_path, architecture, fetch_service,
        cache_directory, finalize, user, firmware_root, prune_policy,
        command_path, library_path, inputs, input_count, NULL, 0, event_sink,
        event_sink_user);
}

int cbs_build_standalone_with_events_policy_path(
    const char *recipe, const char *workspace, const char *package_path,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    const char *command_path, const char *library_path,
    CbsBuildEventSink event_sink, void *event_sink_user) {
    return cbs_build_standalone_with_events_policy_path_inputs(
        recipe, workspace, package_path, architecture, fetch_service,
        cache_directory, finalize, user, firmware_root, prune_policy,
        command_path, library_path, NULL, 0, event_sink, event_sink_user);
}

int cbs_build_standalone_with_events_policy(
    const char *recipe, const char *workspace, const char *package_path,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    const char *firmware_root, const CbsPrunePolicy *prune_policy,
    CbsBuildEventSink event_sink, void *event_sink_user) {
    return cbs_build_standalone_with_events_policy_path(
        recipe, workspace, package_path, architecture, fetch_service,
        cache_directory, finalize, user, firmware_root, prune_policy, NULL,
        NULL,
        event_sink, event_sink_user);
}

int cbs_build_standalone_with_events(
    const char *recipe, const char *workspace, const char *package_path,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user,
    CbsBuildEventSink event_sink, void *event_sink_user) {
    return cbs_build_standalone_with_events_policy(
        recipe, workspace, package_path, architecture, fetch_service,
        cache_directory, finalize, user, NULL, NULL, event_sink,
        event_sink_user);
}
int cbs_build_standalone_with_cache_policy(
    const char *recipe, const char *workspace, const char *package_path,
    const char *architecture, const CbsFetchService *fetch_service,
    const char *cache_directory, CbsFinalizePolicy finalize, void *user) {
    return cbs_build_standalone_with_events(
        recipe, workspace, package_path, architecture, fetch_service,
        cache_directory, finalize, user, NULL, NULL);
}
/* Use the standalone pipeline without a finalization callback. */
int cbs_build_standalone_with_cache(const char *recipe, const char *workspace,
                                    const char *package_path,
                                    const char *architecture,
                                    const CbsFetchService *fetch_service,
                                    const char *cache_directory) {
    return cbs_build_standalone_with_cache_policy(
        recipe, workspace, package_path, architecture, fetch_service,
        cache_directory, NULL, NULL);
}
/* Compatibility wrapper for the default source-cache pipeline. */
int cbs_build_standalone(const char *recipe, const char *workspace,
                         const char *package_path, const char *architecture,
                         const CbsFetchService *fetch_service) {
    return cbs_build_standalone_with_cache(recipe, workspace, package_path,
                                           architecture, fetch_service, NULL);
}
