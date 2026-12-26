/* Allocation, construction, and destruction of the CPDL abstract syntax tree.
 */
#include "cbs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Allocate zeroed memory and abort with a stable status on exhaustion. */
void *cbs_allocate(size_t size) {
    void *pointer = calloc(1, size);

    if (pointer == NULL) {
        fputs("cbs: fatal: memory allocation failed\n", stderr);
        exit(70);
    }
    return pointer;
}

/* Resize an allocation while preserving its existing contents. */
void *cbs_reallocate(void *pointer, size_t size) {
    void *result = realloc(pointer, size);

    if (result == NULL && size != 0) {
        fputs("cbs: fatal: memory allocation failed\n", stderr);
        exit(70);
    }
    return result;
}

/* Copy exactly length bytes and append a string terminator. */
char *cbs_duplicate_range(const char *start, size_t length) {
    char *result = cbs_allocate(length + 1);

    memcpy(result, start, length);
    result[length] = '\0';
    return result;
}

/* Duplicate a complete NUL-terminated string. */
char *cbs_duplicate(const char *text) {
    return cbs_duplicate_range(text, strlen(text));
}

/* Create one empty AST node with its source location attached. */
CbsNode *cbs_node_create(CbsNodeKind kind, CbsLocation location) {
    CbsNode *node = cbs_allocate(sizeof(*node));

    node->kind = kind;
    node->location = location;
    node->number = -1;
    return node;
}

/* Append a child while growing the parent's child-pointer array. */
void cbs_node_add(CbsNode *parent, CbsNode *child) {
    size_t capacity;

    if (parent->child_count == parent->child_capacity) {
        capacity = parent->child_capacity == 0 ? 8 : parent->child_capacity * 2;
        parent->children = cbs_reallocate(parent->children,
                                          capacity * sizeof(*parent->children));
        parent->child_capacity = capacity;
    }
    parent->children[parent->child_count++] = child;
}

/* Recursively release an AST node and all owned child data. */
void cbs_node_destroy(CbsNode *node) {
    size_t index;

    if (node == NULL)
        return;
    for (index = 0; index < node->child_count; ++index)
        cbs_node_destroy(node->children[index]);
    free(node->children);
    free(node->name);
    free(node->value);
    free(node->second_value);
    free(node);
}

/* Release token text and storage after parsing is complete. */
void cbs_token_list_destroy(CbsTokenList *tokens) {
    size_t index;

    for (index = 0; index < tokens->count; ++index)
        free(tokens->items[index].text);
    free(tokens->items);
    tokens->items = NULL;
    tokens->count = 0;
    tokens->capacity = 0;
}

const char *cbs_verbatim_relative_path(const CbsNode *item) {
    static const char prefix[] = "${dest}/";
    const char *relative, *part;

    if (item == NULL || item->value == NULL ||
        strncmp(item->value, prefix, sizeof(prefix) - 1) != 0)
        return NULL;
    relative = item->value + sizeof(prefix) - 1;
    if (relative[0] == '\0' || relative[0] == '/' ||
        strpbrk(relative, "*?[") != NULL || relative[strlen(relative) - 1] == '/' ||
        strstr(relative, "${") != NULL)
        return NULL;
    /* No `..` component.  This is cbs_validate_stage_path's rule with the
     * strictest policy, written out because ast.o links into binaries that do
     * not link runtime.o, where that function lives. */
    for (part = relative; *part != '\0';) {
        const char *end = strchr(part, '/');
        size_t length = end != NULL ? (size_t)(end - part) : strlen(part);
        if (length == 2 && strncmp(part, "..", 2) == 0)
            return NULL;
        part = end != NULL ? end + 1 : part + length;
    }
    return relative;
}

/* One path that stays where it is put: not empty, not absolute, no empty, `.`
 * or `..` component, no backslash or control byte.  Written here for the same
 * reason as cbs_verbatim_relative_path. */
static int plain_relative_path(const char *path) {
    const char *part;

    if (path == NULL || path[0] == '\0' || path[0] == '/' ||
        path[strlen(path) - 1] == '/')
        return 0;
    for (part = path; *part != '\0'; ++part)
        if (*part == '\\' || (unsigned char)*part < 0x20 || *part == 0x7f)
            return 0;
    for (part = path; *part != '\0';) {
        const char *end = strchr(part, '/');
        size_t length = end != NULL ? (size_t)(end - part) : strlen(part);
        if (length == 0 || (length == 1 && part[0] == '.') ||
            (length == 2 && strncmp(part, "..", 2) == 0))
            return 0;
        part = end != NULL ? end + 1 : part + length;
    }
    return 1;
}

const char *cbs_lock_property(const CbsNode *lock, const char *name) {
    size_t index;

    if (lock == NULL || lock->kind != CBS_NODE_LOCK)
        return NULL;
    for (index = 0; index < lock->child_count; ++index)
        if (lock->children[index]->name != NULL &&
            strcmp(lock->children[index]->name, name) == 0)
            return lock->children[index]->value;
    return NULL;
}

const char *cbs_lock_into_relative(const CbsNode *lock) {
    static const char prefix[] = "${build}/";
    const char *into = cbs_lock_property(lock, "into");

    if (into == NULL || strncmp(into, prefix, sizeof(prefix) - 1) != 0 ||
        strchr(into + sizeof(prefix) - 1, '$') != NULL ||
        !plain_relative_path(into + sizeof(prefix) - 1))
        return NULL;
    return into + sizeof(prefix) - 1;
}

int cbs_lock_member(const CbsNode *lock, const char *name, const char *version,
                    char *output, size_t size) {
    const char *file = cbs_lock_property(lock, "file");
    size_t used = 0;

    if (file == NULL || name == NULL || version == NULL || size == 0)
        return 0;
    while (*file != '\0') {
        const char *text = NULL;
        size_t length = 1;
        if (strncmp(file, "${name}", 7) == 0) {
            text = name;
            length = 7;
        } else if (strncmp(file, "${version}", 10) == 0) {
            text = version;
            length = 10;
        } else if (*file == '$') {
            return 0;
        }
        if (text != NULL) {
            size_t count = strlen(text);
            if (used + count >= size)
                return 0;
            memcpy(output + used, text, count);
            used += count;
        } else {
            if (used + 1 >= size)
                return 0;
            output[used++] = *file;
        }
        file += length;
    }
    output[used] = '\0';
    return plain_relative_path(output);
}
