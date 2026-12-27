/* Child-process execution, limits, timeouts, and process-group cleanup. */
#define _POSIX_C_SOURCE 200809L

#include "cbs.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <limits.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    /* NULL-terminated child argument vector under construction. */
    char **items;
    /* Number of initialized argument pointers. */
    size_t count;
    /* Allocated pointer capacity. */
    size_t capacity;
} StringList;

static volatile sig_atomic_t active_child;
static volatile sig_atomic_t interrupted;

int cbs_command_path_is_valid(const char *command_path) {
    const char *cursor;
    if (command_path == NULL || command_path[0] == '\0')
        return 0;
    cursor = command_path;
    while (1) {
        const char *end = strchr(cursor, ':');
        size_t length = end == NULL ? strlen(cursor) : (size_t)(end - cursor);
        size_t index;
        if (length == 0 || cursor[0] != '/')
            return 0;
        for (index = 0; index + 1 < length; ++index) {
            if (cursor[index] == '/' &&
                ((cursor[index + 1] == '.' &&
                  (index + 2 == length || cursor[index + 2] == '/')) ||
                 (cursor[index + 1] == '.' && index + 2 < length &&
                  cursor[index + 2] == '.' &&
                  (index + 3 == length || cursor[index + 3] == '/'))))
                return 0;
        }
        if (end == NULL)
            break;
        cursor = end + 1;
    }
    return 1;
}

int cbs_library_path_is_valid(const char *library_path) {
    return cbs_command_path_is_valid(library_path);
}

static unsigned long long usage_cpu_ms(const struct rusage *usage) {
    return (unsigned long long)usage->ru_utime.tv_sec * 1000ULL +
           (unsigned long long)usage->ru_utime.tv_usec / 1000ULL +
           (unsigned long long)usage->ru_stime.tv_sec * 1000ULL +
           (unsigned long long)usage->ru_stime.tv_usec / 1000ULL;
}

/* Deliver one structured event while keeping callback data synchronous. */
/* The one emit path.  cbs_emit_build_event is this with no command result,
 * which is every event that is not a command's end. */
static int emit_event(const CbsExecutionContext *context, const char *type,
                      const char *phase, const char *command,
                      const char *message, int status, int exit_status,
                      int signal, long duration_ms,
                      unsigned long long stdout_bytes,
                      unsigned long long stderr_bytes) {
    CbsBuildEvent event;
    CbsExecutionContext *mutable_context = (CbsExecutionContext *)context;
    struct timespec now;
    unsigned long long sequence;

    if (context == NULL)
        return 1;
    /* Advance before the sink check, so a build numbers its events -- and the
     * command logs named from them -- identically whether or not anyone is
     * listening.  CBS_LOG_DIR is an opt-in a caller may set with no sink at
     * all, and a counter that stalled there named every log command-1.log. */
    sequence = mutable_context->sequence_counter != NULL
                   ? ++*mutable_context->sequence_counter
                   : ++mutable_context->event_sequence;
    if (context->event_sink == NULL)
        return 1;
    memset(&event, 0, sizeof(event));
    event.version = 1;
    event.type = type;
    event.sequence = sequence;
    event.exit_status = exit_status;
    event.signal = signal;
    if (clock_gettime(CLOCK_REALTIME, &now) == 0)
        event.timestamp_ms = (unsigned long long)now.tv_sec * 1000ULL +
                             (unsigned long long)now.tv_nsec / 1000000ULL;
    event.build_id = context->build_id;
    event.package_name = context->name;
    event.package_version = context->version;
    event.package_release = context->release;
    event.arch = context->arch;
    event.phase = phase == NULL ? context->current_phase : phase;
    event.command = command;
    event.arguments = context->current_arguments;
    event.environment_names = context->current_environment_names;
    event.working_directory = context->working_directory;
    event.log_path = context->current_log_path;
    event.cpu_ms = context->current_cpu_ms;
    event.max_memory_bytes = context->current_max_memory_bytes;
    event.source_bytes = context->current_source_bytes;
    event.fetch_duration_ms = context->current_fetch_duration_ms;
    event.tree_bytes = context->current_tree_bytes;
    event.tree_files = context->current_tree_files;
    event.artifact_bytes = context->current_artifact_bytes;
    event.message = message;
    event.path = context->current_prune_path;
    event.rule = context->current_prune_rule;
    event.prune_bytes = context->current_prune_bytes;
    event.status = status;
    event.duration_ms = duration_ms;
    event.stdout_bytes = stdout_bytes;
    event.stderr_bytes = stderr_bytes;
    return context->event_sink(&event, context->event_sink_user);
}

int cbs_emit_build_event(const CbsExecutionContext *context, const char *type,
                         const char *phase, const char *command,
                         const char *message, int status, long duration_ms,
                         unsigned long long stdout_bytes,
                         unsigned long long stderr_bytes) {
    return emit_event(context, type, phase, command, message, status, 0, 0,
                      duration_ms, stdout_bytes, stderr_bytes);
}

int cbs_emit_command_end(const CbsExecutionContext *context, const char *phase,
                         const char *command, const char *message, int status,
                         int exit_status, int signal, long duration_ms,
                         unsigned long long stdout_bytes,
                         unsigned long long stderr_bytes) {
    return emit_event(context, "command-end", phase, command, message, status,
                      exit_status, signal, duration_ms, stdout_bytes,
                      stderr_bytes);
}

/* Forward SIGINT to the active child process group. */
static void forward_interrupt(int signal_number) {
    (void)signal_number;
    interrupted = 1;
    if (active_child > 0)
        kill(-active_child, SIGTERM);
}

/* Before exec and before redirecting stderr to the recipe, explain exit 125
 * to the composer. Avoid stdio locks inherited across fork. */
static void report_limit(const char *name, rlim_t hard, const char *unit) {
    static const char reason[] = " exceeds inherited hard limit ";
    char message[128], digits[sizeof(rlim_t) * CHAR_BIT];
    size_t length = strlen(name), count = 0;

    memcpy(message, name, length);
    memcpy(message + length, reason, sizeof(reason) - 1);
    length += sizeof(reason) - 1;
    do {
        digits[count++] = (char)('0' + hard % 10);
        hard /= 10;
    } while (hard != 0);
    while (count != 0)
        message[length++] = digits[--count];
    memcpy(message + length, unit, strlen(unit));
    length += strlen(unit);
    message[length++] = '\n';
    (void)write(STDERR_FILENO, message, length);
}

static int apply_limit(int resource, const char *name, long value,
                       long default_value, unsigned long multiplier,
                       const char *unit) {
    struct rlimit limit;
    unsigned long long selected = value > 0 ? (unsigned long long)value
                                            : (unsigned long long)default_value;
    if (getrlimit(resource, &limit) != 0)
        return 0;
    /* Compare before multiplying. Keep a lower hard limit exactly, even
     * when it is not a whole number of MiB. */
    if (selected > (unsigned long long)limit.rlim_max / multiplier) {
        if (limit.rlim_max == RLIM_INFINITY)
            return 0; /* Conversion overflow, not an inherited cap. */
        if (value > 0) {
            report_limit(name, limit.rlim_max, unit);
            return 0;
        }
    } else {
        limit.rlim_max = (rlim_t)(selected * multiplier);
    }
    limit.rlim_cur = limit.rlim_max;
    return setrlimit(resource, &limit) == 0;
}

static int apply_child_limits(const CbsExecutionContext *context,
                              long timeout_ms) {
    long default_cpu = timeout_ms > 0 ? (timeout_ms - 1) / 1000 + 2 : 86400;
    /* CBS_LIMIT_UNLIMITED leaves both inherited limits alone (#324). */
    return (context->limits.address_space_mb == CBS_LIMIT_UNLIMITED ||
            apply_limit(RLIMIT_AS, "RLIMIT_AS", context->limits.address_space_mb,
                        8192, 1024UL * 1024UL, " bytes")) &&
           apply_limit(RLIMIT_FSIZE, "RLIMIT_FSIZE", context->limits.file_size_mb,
                       16384, 1024UL * 1024UL, " bytes") &&
           apply_limit(RLIMIT_CPU, "RLIMIT_CPU", context->limits.cpu_seconds,
                       default_cpu, 1, " seconds") &&
           apply_limit(RLIMIT_NOFILE, "RLIMIT_NOFILE", context->limits.open_files,
                       4096, 1, "") &&
           apply_limit(RLIMIT_NPROC, "RLIMIT_NPROC", context->limits.processes,
                       4096, 1, "");
}

/* Build the child's descriptor table instead of inheriting it.  CBS already
 * constructs the child environment rather than passing its own on, and a
 * descriptor is part of that environment: without this a recipe command
 * receives the composer's `--events-fd`, the open events file, and whatever
 * the parent happened to leak, every one of them writable.  It also means a
 * nested `cbs` sees whichever descriptors the outer one held, so a test that
 * needs a closed descriptor cannot assume an unused number is closed.
 *
 * Enumerate rather than loop to the limit: a soft RLIMIT_NOFILE of 2^20 is
 * ordinary, and a million close() calls per command is not. */
static void close_inherited_descriptors(void) {
    DIR *directory = opendir("/proc/self/fd");
    struct dirent *entry;
    int keep;
    if (directory == NULL) {
        /* A lower NOFILE does not close descriptors already open. Keep
         * scanning up to the standalone default even under a lower cap. */
        int descriptor;
        for (descriptor = STDERR_FILENO + 1; descriptor < 4096; ++descriptor)
            close(descriptor);
        return;
    }
    keep = dirfd(directory);
    while ((entry = readdir(directory)) != NULL) {
        char *end;
        long value = strtol(entry->d_name, &end, 10);
        if (end == entry->d_name || *end != '\0')
            continue;
        if (value <= STDERR_FILENO || value == (long)keep ||
            value > (long)INT_MAX)
            continue;
        close((int)value);
    }
    closedir(directory);
}

/* Check whether a recipe attempts to invoke a prohibited shell utility. */
int cbs_is_forbidden_executable(const char *value) {
    static const char *const forbidden[] = {"sh",  "bash", "dash", "ash",
                                            "ksh", "zsh",  "env"};
    const char *base = strrchr(value, '/');
    size_t index;

    base = base == NULL ? value : base + 1;
    for (index = 0; index < sizeof(forbidden) / sizeof(forbidden[0]); ++index) {
        if (strcmp(base, forbidden[index]) == 0)
            return 1;
    }
    return 0;
}

/* Check whether a compiler name violates the toolchain policy. */
int cbs_is_forbidden_compiler(const char *value) {
    const char *base = strrchr(value == NULL ? "" : value, '/');
    base = base == NULL ? value : base + 1;
    return base != NULL &&
           (strcmp(base, "cc") == 0 || strcmp(base, "gcc") == 0 ||
            strcmp(base, "clang") == 0 || strcmp(base, "g++") == 0 ||
            strcmp(base, "c++") == 0);
}

/* Append an owned string to a dynamically growing argument list. */
static void string_list_add(StringList *list, char *value) {
    size_t capacity;

    if (list->count == list->capacity) {
        capacity = list->capacity == 0 ? 8 : list->capacity * 2;
        list->items =
            cbs_reallocate(list->items, capacity * sizeof(*list->items));
        list->capacity = capacity;
    }
    list->items[list->count++] = value;
}

/* Add the NULL terminator required by execve. */
static void string_list_terminate(StringList *list) {
    string_list_add(list, NULL);
}

/* Release every string and pointer in an argument list. */
static void string_list_destroy(StringList *list) {
    size_t index;

    for (index = 0; index < list->count; ++index)
        free(list->items[index]);
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

static const char *context_value(const CbsExecutionContext *context,
                                 const char *name, size_t length, char *number,
                                 size_t number_size) {
    size_t index;

    if (length == 4 && strncmp(name, "name", length) == 0)
        return context->name;
    if (length == 7 && strncmp(name, "version", length) == 0)
        return context->version;
    if (length == 7 && strncmp(name, "release", length) == 0) {
        snprintf(number, number_size, "%ld", context->release);
        return number;
    }
    if (length == 4 && strncmp(name, "arch", length) == 0)
        return context->arch;
    if (length == 7 && strncmp(name, "triplet", length) == 0) {
        if (strcmp(context->arch, "x86_64") == 0)
            return "x86_64-linux-gnu";
        if (strcmp(context->arch, "aarch64") == 0)
            return "aarch64-linux-gnu";
        if (strcmp(context->arch, "riscv64") == 0)
            return "riscv64-linux-gnu";
        return NULL;
    }
    if (length == 3 && strncmp(name, "src", length) == 0)
        return context->src;
    if (length == 5 && strncmp(name, "build", length) == 0)
        return context->build;
    if (length == 4 && strncmp(name, "dest", length) == 0)
        return context->dest;
    if (length == 8 && strncmp(name, "case.dir", length) == 0)
        return context->case_directory;
    if (length == 8 && strncmp(name, "firmware", length) == 0)
        return context->firmware_root;
    if (length == 4 && strncmp(name, "jobs", length) == 0) {
        snprintf(number, number_size, "%ld", context->jobs);
        return number;
    }
    if (length > 7 && strncmp(name, "source.", 7) == 0) {
        for (index = 0; index < context->source_count; ++index) {
            if (strlen(context->sources[index].name) == length - 7 &&
                strncmp(context->sources[index].name, name + 7, length - 7) ==
                    0)
                return context->sources[index].path;
        }
    }
    if (length > 6 && strncmp(name, "input.", 6) == 0) {
        for (index = 0; index < context->input_count; ++index)
            if (strlen(context->inputs[index].name) == length - 6 &&
                strncmp(context->inputs[index].name, name + 6,
                        length - 6) == 0)
                return context->inputs[index].path;
    }
    if (length > 7 && (strncmp(name, "stdout.", 7) == 0 ||
                       strncmp(name, "stderr.", 7) == 0)) {
        int stderr_stream = strncmp(name, "stderr.", 7) == 0;
        for (index = 0; index < context->output_binding_count; ++index)
            if (context->output_bindings[index].stderr_stream == stderr_stream &&
                strlen(context->output_bindings[index].name) == length - 7 &&
                strncmp(context->output_bindings[index].name, name + 7,
                        length - 7) == 0)
                return context->output_bindings[index].value;
    }
    if (length > 5 && strncmp(name, "glob.", 5) == 0) {
        for (index = 0; index < context->glob_binding_count; ++index)
            if (strlen(context->glob_bindings[index].name) == length - 5 &&
                strncmp(context->glob_bindings[index].name, name + 5,
                        length - 5) == 0)
                return context->glob_bindings[index].value;
    }
    return NULL;
}

static void append_text(char **buffer, size_t *length, size_t *capacity,
                        const char *text, size_t text_length) {
    size_t required = *length + text_length + 1;
    size_t next_capacity;

    if (required > *capacity) {
        next_capacity = *capacity == 0 ? 32 : *capacity;
        while (next_capacity < required)
            next_capacity *= 2;
        *buffer = cbs_reallocate(*buffer, next_capacity);
        *capacity = next_capacity;
    }
    memcpy(*buffer + *length, text, text_length);
    *length += text_length;
    (*buffer)[*length] = '\0';
}

char *cbs_resolve_value(const char *value, int token_kind,
                        const CbsExecutionContext *context) {
    const char *cursor;
    char *result = NULL;
    size_t length = 0;
    size_t capacity = 0;
    char number[64];

    if (value == NULL)
        return cbs_duplicate("");
    if (token_kind == CBS_TOKEN_BLOCK_STRING)
        return cbs_duplicate(value);
    if (token_kind == CBS_TOKEN_CBS_VALUE) {
        const char *resolved = context_value(
            context, value + 1, strlen(value + 1), number, sizeof(number));
        return cbs_duplicate(resolved == NULL ? "" : resolved);
    }
    cursor = value;
    while (*cursor != '\0') {
        const char *opening = strstr(cursor, "${");
        const char *closing;
        const char *resolved;

        if (opening == NULL) {
            append_text(&result, &length, &capacity, cursor, strlen(cursor));
            break;
        }
        append_text(&result, &length, &capacity, cursor,
                    (size_t)(opening - cursor));
        closing = strchr(opening + 2, '}');
        if (closing == NULL)
            break;
        resolved = context_value(context, opening + 2,
                                 (size_t)(closing - (opening + 2)), number,
                                 sizeof(number));
        if (resolved != NULL)
            append_text(&result, &length, &capacity, resolved,
                        strlen(resolved));
        cursor = closing + 1;
    }
    if (result == NULL)
        result = cbs_duplicate("");
    return result;
}

/* Check whether an environment entry has a requested variable name. */
static int environment_has_name(const char *entry, const char *name) {
    size_t length = strlen(name);
    return strncmp(entry, name, length) == 0 && entry[length] == '=';
}

static void environment_set(StringList *environment, const char *name,
                            char *entry) {
    size_t index;

    for (index = 0; index < environment->count; ++index) {
        if (environment_has_name(environment->items[index], name)) {
            free(environment->items[index]);
            environment->items[index] = entry;
            return;
        }
    }
    string_list_add(environment, entry);
}

/* Build one NAME=value environment entry. */
static char *environment_entry(const char *name, const char *value) {
    size_t name_length = strlen(name);
    size_t value_length = strlen(value);
    char *entry = cbs_allocate(name_length + value_length + 2);

    memcpy(entry, name, name_length);
    entry[name_length] = '=';
    memcpy(entry + name_length + 1, value, value_length + 1);
    return entry;
}

static const char *environment_get(const StringList *environment,
                                   const char *name) {
    size_t index;
    size_t length = strlen(name);

    for (index = 0; index < environment->count; ++index) {
        if (environment_has_name(environment->items[index], name))
            return environment->items[index] + length + 1;
    }
    return NULL;
}

/* Join two path components with exactly one separator. */
static char *join_path(const char *left, const char *right) {
    size_t left_length = strlen(left);
    size_t right_length = strlen(right);
    int separator = left_length > 0 && left[left_length - 1] != '/';
    char *path =
        cbs_allocate(left_length + (size_t)separator + right_length + 1);

    memcpy(path, left, left_length);
    if (separator)
        path[left_length++] = '/';
    memcpy(path + left_length, right, right_length + 1);
    return path;
}

static char *resolve_executable(const char *program,
                                const char *working_directory,
                                const StringList *environment) {
    const char *path_value;
    const char *cursor;

    if (strchr(program, '/') != NULL) {
        if (program[0] == '/')
            return cbs_duplicate(program);
        return join_path(working_directory, program);
    }
    path_value = environment_get(environment, "PATH");
    if (path_value == NULL)
        return NULL;
    cursor = path_value;
    while (1) {
        const char *end = strchr(cursor, ':');
        size_t length = end == NULL ? strlen(cursor) : (size_t)(end - cursor);
        char *directory = length == 0 ? cbs_duplicate(working_directory)
                                      : cbs_duplicate_range(cursor, length);
        char *candidate = join_path(directory, program);
        free(directory);
        if (access(candidate, X_OK) == 0)
            return candidate;
        free(candidate);
        if (end == NULL)
            break;
        cursor = end + 1;
    }
    return NULL;
}

char *cbs_resolve_executable(const char *program,
                             const char *working_directory,
                             const char *command_path) {
    StringList environment;
    char *entry;
    char *result;
    memset(&environment, 0, sizeof(environment));
    if (program == NULL || working_directory == NULL ||
        !cbs_command_path_is_valid(command_path))
        return NULL;
    entry = cbs_allocate(strlen(command_path) + 6);
    snprintf(entry, strlen(command_path) + 6, "PATH=%s", command_path);
    string_list_add(&environment, entry);
    result = resolve_executable(program, working_directory, &environment);
    string_list_destroy(&environment);
    return result;
}

/* Parse a validated CPDL duration into milliseconds. */
static long duration_milliseconds(const char *duration) {
    char *end;
    long value = strtol(duration, &end, 10);

    if (strcmp(end, "ms") == 0)
        return value;
    if (strcmp(end, "s") == 0)
        return value * 1000;
    if (strcmp(end, "m") == 0)
        return value * 60 * 1000;
    return value * 60 * 60 * 1000;
}

static long elapsed_milliseconds(const struct timespec *start,
                                 const struct timespec *now) {
    long seconds = (long)(now->tv_sec - start->tv_sec);
    long nanoseconds = now->tv_nsec - start->tv_nsec;
    return seconds * 1000 + nanoseconds / 1000000;
}

/* Wait for a child, escalating from interrupt to timeout termination. */
static int wait_for_child(pid_t child, long timeout_ms, int *status) {
    struct timespec start;
    struct timespec now;
    struct timespec pause_time;
    pid_t result;

    if (timeout_ms <= 0) {
        while (waitpid(child, status, 0) < 0) {
            if (errno != EINTR)
                return -1;
            if (interrupted)
                break;
        }
        if (interrupted) {
            kill(-child, SIGKILL);
            while (waitpid(child, status, 0) < 0 && errno == EINTR)
                ;
            return 0;
        }
        return 1;
    }
    clock_gettime(CLOCK_MONOTONIC, &start);
    pause_time.tv_sec = 0;
    pause_time.tv_nsec = 10000000;
    while (1) {
        result = waitpid(child, status, WNOHANG);
        if (result == child)
            return 1;
        if (interrupted)
            break;
        if (result < 0)
            return -1;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (elapsed_milliseconds(&start, &now) >= timeout_ms)
            break;
        nanosleep(&pause_time, NULL);
    }
    kill(-child, SIGTERM);
    clock_gettime(CLOCK_MONOTONIC, &start);
    pause_time.tv_sec = 0;
    pause_time.tv_nsec = 10000000;
    while ((result = waitpid(child, status, WNOHANG)) == 0) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (elapsed_milliseconds(&start, &now) >= 1000)
            break;
        nanosleep(&pause_time, NULL);
    }
    if (result == 0) {
        kill(-child, SIGKILL);
        while (waitpid(child, status, 0) < 0 && errno == EINTR)
            ;
    }
    return 0;
}

static void runtime_error(const CbsNode *run,
                          const CbsExecutionContext *context, const char *code,
                          const char *message) {
    cbs_diagnostic(context->recipe_path, context->recipe_source, run->location,
                   "error", code, CBS_DIAG_RUNTIME, message);
}

/* Read one bounded captured stream and apply the one-line binding contract. */
static int read_captured_stream(FILE *capture, char *output, size_t *length,
                                int one_line, const char *stream,
                                const CbsNode *run,
                                const CbsExecutionContext *context) {
    rewind(capture);
    *length = fread(output, 1, 65536, capture);
    output[*length] = '\0';
    if (*length == 65536 || fgetc(capture) != EOF) {
        char message[128];
        snprintf(message, sizeof(message), "process %s exceeds the 64 KiB limit",
                 stream);
        runtime_error(run, context, "CPDL-E4001", message);
        return 0;
    }
    if (one_line) {
        while (*length > 0 &&
               (output[*length - 1] == '\n' ||
                output[*length - 1] == '\r' || output[*length - 1] == ' ' ||
                output[*length - 1] == '\t'))
            output[--*length] = '\0';
        {
            size_t leading = 0;
            while (output[leading] == ' ' || output[leading] == '\t')
                ++leading;
            if (leading != 0) {
                memmove(output, output + leading, *length - leading + 1);
                *length -= leading;
            }
        }
        if (strchr(output, '\n') != NULL || strchr(output, '\r') != NULL) {
            char message[128];
            snprintf(message, sizeof(message), "process %s must be one line",
                     stream);
            runtime_error(run, context, "CPDL-E4001", message);
            return 0;
        }
    }
    return 1;
}

/* Write one captured stream to a confined recipe path. */
static int write_captured_stream(const char *logical, const char *output,
                                 size_t length, const char *stream,
                                 const CbsNode *run,
                                 const CbsExecutionContext *context) {
    char *path = cbs_resolve_confined_path(logical, context);
    int descriptor;
    size_t written = 0;

    if (path == NULL) {
        char message[128];
        snprintf(message, sizeof(message),
                 "%s file path is outside an execution root", stream);
        runtime_error(run, context, "CPDL-E4001", message);
        return 0;
    }
    descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (descriptor < 0) {
        char message[128];
        snprintf(message, sizeof(message), "cannot open %s file", stream);
        runtime_error(run, context, "CPDL-E4001", message);
        free(path);
        return 0;
    }
    while (written < length) {
        ssize_t count = write(descriptor, output + written, length - written);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            char message[128];
            snprintf(message, sizeof(message), "cannot write %s file", stream);
            close(descriptor);
            free(path);
            runtime_error(run, context, "CPDL-E4001", message);
            return 0;
        }
        written += (size_t)count;
    }
    if (close(descriptor) != 0) {
        char message[128];
        snprintf(message, sizeof(message), "cannot close %s file", stream);
        free(path);
        runtime_error(run, context, "CPDL-E4001", message);
        return 0;
    }
    free(path);
    return 1;
}

/* Preserve captured output in the command log after the child exits. */
static void append_captured_log(const char *path, const char *output,
                                size_t length) {
    int descriptor;
    size_t written = 0;
    if (path == NULL || path[0] == '\0' || length == 0)
        return;
    descriptor = open(path, O_WRONLY | O_APPEND);
    if (descriptor < 0)
        return;
    while (written < length) {
        ssize_t count = write(descriptor, output + written, length - written);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        written += (size_t)count;
    }
    close(descriptor);
}

/* Add a captured one-line value to the interpolation binding table. */
static void bind_captured_output(CbsExecutionContext *context,
                                 const CbsNode *item, const char *output) {
    if (context->output_binding_count == context->output_binding_capacity) {
        size_t next = context->output_binding_capacity == 0
                          ? 4
                          : context->output_binding_capacity * 2;
        context->output_bindings = cbs_reallocate(
            context->output_bindings, next * sizeof(*context->output_bindings));
        context->output_binding_capacity = next;
    }
    context->output_bindings[context->output_binding_count].name = item->name;
    context->output_bindings[context->output_binding_count].value =
        cbs_duplicate(output);
    context->output_bindings[context->output_binding_count].stderr_stream =
        item->stderr_stream;
    context->output_binding_count++;
}

/* Resolve and execute one CPDL run operation under resource limits. */
int cbs_execute_run(const CbsNode *run, const CbsExecutionContext *context) {
    StringList arguments;
    StringList environment;
    char *program;
    char *executable;
    long expected_status = 0;
    long timeout_ms = 0;
    size_t index;
    pid_t child;
    int status = 0;
    int wait_result;
    char message[512];
    FILE *capture = NULL;
    FILE *stderr_capture = NULL;
    char output[65537];
    char stderr_output[65537];
    size_t output_length = 0;
    size_t stderr_output_length = 0;
    int capture_stdout = 0;
    int capture_stderr = 0;
    int stdout_value = 0;
    int stderr_value = 0;
    int stdout_file = 0;
    int stderr_file = 0;
    const char *stdout_file_logical = NULL;
    const char *stderr_file_logical = NULL;
    struct timespec command_start;
    struct timespec command_end;
    int command_event_status;
    int command_exit_status;
    int command_signal;
    int log_fd = -1;
    char log_path[4096] = {0};
    char command_arguments[4096];
    size_t command_arguments_length = 0;
    char environment_names[4096];
    size_t environment_names_length = 0;
    CbsExecutionContext *mutable_context = (CbsExecutionContext *)context;
    struct rusage usage_before;
    struct rusage usage_after;

    memset(&arguments, 0, sizeof(arguments));
    memset(&environment, 0, sizeof(environment));
    program = cbs_resolve_value(run->value, run->flag, context);
    if (cbs_is_forbidden_executable(program)) {
        runtime_error(run, context, "CPDL-E4001",
                      "command interpreters are not valid run executables");
        free(program);
        return 0;
    }
    string_list_add(&arguments, cbs_duplicate(program));
    {
        const char *command_path = context->command_path;
        char *path_environment;
        if (command_path == NULL)
            command_path = CBS_DEFAULT_COMMAND_PATH;
        if (!cbs_command_path_is_valid(command_path)) {
            runtime_error(run, context, "CPDL-E4001",
                          "command PATH policy is invalid");
            free(program);
            string_list_destroy(&arguments);
            return 0;
        }
        path_environment = cbs_allocate(strlen(command_path) + 6);
        snprintf(path_environment, strlen(command_path) + 6, "PATH=%s",
                 command_path);
        string_list_add(&environment, path_environment);
    }
    /* Give reproducible-build-aware tools a stable epoch instead of the wall
     * clock. An explicit CPDL epoch binding can replace this default later. */
    string_list_add(&environment, cbs_duplicate("SOURCE_DATE_EPOCH=0"));
    if (context->compiler != NULL)
        environment_set(&environment, "CC",
                        environment_entry("CC", context->compiler));
    for (index = 0; index < context->environment_count; ++index)
        environment_set(&environment, context->environment[index].name,
                        environment_entry(context->environment[index].name,
                                          context->environment[index].value));
    for (index = 0; index < run->child_count; ++index) {
        const CbsNode *item = run->children[index];
        if (item->kind == CBS_NODE_ARGUMENT) {
            string_list_add(&arguments, cbs_resolve_value(item->value,
                                                          item->flag, context));
        } else if (item->kind == CBS_NODE_RUN_INPUT) {
            for (size_t input_index = 0; input_index < context->input_count;
                 ++input_index) {
                if (strcmp(context->inputs[input_index].name, item->value) == 0) {
                    string_list_add(&arguments,
                                    cbs_duplicate(context->inputs[input_index].path));
                    break;
                }
            }
        } else if (item->kind == CBS_NODE_RUN_GLOB) {
            char **matches = NULL;
            size_t match_count = 0;
            size_t match_index;
            if (!cbs_expand_glob(item->value, context, &matches,
                                 &match_count)) {
                runtime_error(run, context, "CPDL-E4001",
                              "run argument glob is outside an execution root");
                free(program);
                string_list_destroy(&arguments);
                string_list_destroy(&environment);
                return 0;
            }
            if ((item->number >= 0 &&
                 match_count != (size_t)item->number) ||
                (item->number < 0 && match_count == 0)) {
                runtime_error(run, context, "CPDL-E4001",
                              "run argument glob matched an unexpected number of paths");
                for (match_index = 0; match_index < match_count; ++match_index)
                    free(matches[match_index]);
                free(matches);
                free(program);
                string_list_destroy(&arguments);
                string_list_destroy(&environment);
                return 0;
            }
            for (match_index = 0; match_index < match_count; ++match_index)
                string_list_add(&arguments, matches[match_index]);
            free(matches);
        } else if (item->kind == CBS_NODE_RUN_ENV) {
            char *value = cbs_resolve_value(item->value, item->flag, context);
            environment_set(&environment, item->name,
                            environment_entry(item->name, value));
            free(value);
        } else if (item->kind == CBS_NODE_RUN_EXPECT) {
            expected_status = item->number;
        } else if (item->kind == CBS_NODE_RUN_TIMEOUT) {
            timeout_ms = duration_milliseconds(item->value);
        } else if (item->kind == CBS_NODE_RUN_STDOUT_ASSERT ||
                   item->kind == CBS_NODE_RUN_STDOUT_BIND) {
            if (item->stderr_stream) {
                capture_stderr = 1;
                stderr_value = 1;
            } else {
                capture_stdout = 1;
                stdout_value = 1;
            }
        } else if (item->kind == CBS_NODE_RUN_STDOUT_FILE) {
            if (item->stderr_stream) {
                capture_stderr = 1;
                stderr_file = 1;
                stderr_file_logical = item->value;
            } else {
                capture_stdout = 1;
                stdout_file = 1;
                stdout_file_logical = item->value;
            }
        }
    }
    if (capture_stdout) {
        capture = tmpfile();
        if (capture == NULL) {
            runtime_error(run, context, "CPDL-E4001",
                          "cannot capture process stdout");
            free(program);
            string_list_destroy(&arguments);
            string_list_destroy(&environment);
            return 0;
        }
    }
    if (capture_stderr) {
        stderr_capture = tmpfile();
        if (stderr_capture == NULL) {
            runtime_error(run, context, "CPDL-E4001",
                          "cannot capture process stderr");
            if (capture != NULL)
                fclose(capture);
            free(program);
            string_list_destroy(&arguments);
            string_list_destroy(&environment);
            return 0;
        }
    }
    for (index = 0; index < arguments.count; ++index) {
        size_t length = strlen(arguments.items[index]);
        if (command_arguments_length != 0 &&
            command_arguments_length + 1 < sizeof(command_arguments))
            command_arguments[command_arguments_length++] = ' ';
        if (command_arguments_length + length >= sizeof(command_arguments)) {
            runtime_error(run, context, "CPDL-E4001",
                          "command argument list exceeds event limit");
            free(program);
            string_list_destroy(&arguments);
            string_list_destroy(&environment);
            return 0;
        }
        memcpy(command_arguments + command_arguments_length,
               arguments.items[index], length);
        command_arguments_length += length;
    }
    command_arguments[command_arguments_length] = '\0';
    mutable_context->current_arguments = command_arguments;
    for (index = 0; index < environment.count; ++index) {
        const char *separator = strchr(environment.items[index], '=');
        size_t length = separator == NULL ? strlen(environment.items[index])
                                          : (size_t)(separator - environment.items[index]);
        if (environment_names_length != 0 &&
            environment_names_length + 1 >= sizeof(environment_names)) {
            runtime_error(run, context, "CPDL-E4001",
                          "environment name list exceeds event limit");
            mutable_context->current_arguments = NULL;
            free(program);
            string_list_destroy(&arguments);
            string_list_destroy(&environment);
            return 0;
        }
        if (environment_names_length != 0)
            environment_names[environment_names_length++] = ',';
        if (environment_names_length + length >= sizeof(environment_names)) {
            runtime_error(run, context, "CPDL-E4001",
                          "environment name list exceeds event limit");
            mutable_context->current_arguments = NULL;
            free(program);
            string_list_destroy(&arguments);
            string_list_destroy(&environment);
            return 0;
        }
        memcpy(environment_names + environment_names_length,
               environment.items[index], length);
        environment_names_length += length;
    }
    environment_names[environment_names_length] = '\0';
    mutable_context->current_environment_names = environment_names;
    executable =
        resolve_executable(program, context->working_directory, &environment);
    if (executable == NULL) {
        snprintf(message, sizeof(message), "cannot resolve executable `%s`",
                 program);
        runtime_error(run, context, "CPDL-E4001", message);
        free(program);
        string_list_destroy(&arguments);
        string_list_destroy(&environment);
        return 0;
    }
    if (context->log_directory != NULL) {
        /* Name the log from the build's counter, not a copy's: two phases
         * whose copies start level would otherwise name the same file and
         * the later command would overwrite the earlier one's log. */
        if (snprintf(log_path, sizeof(log_path), "%s/command-%llu.log",
                     context->log_directory,
                     (context->sequence_counter != NULL
                          ? *context->sequence_counter
                          : context->event_sequence) + 1) >=
            (int)sizeof(log_path)) {
            runtime_error(run, context, "CPDL-E4001",
                          "command log path is too long");
            free(executable);
            free(program);
            if (capture != NULL)
                fclose(capture);
            if (stderr_capture != NULL)
                fclose(stderr_capture);
            string_list_destroy(&arguments);
            string_list_destroy(&environment);
            return 0;
        }
        log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (log_fd < 0) {
            runtime_error(run, context, "CPDL-E4001", "cannot open command log");
            free(executable);
            free(program);
            if (capture != NULL)
                fclose(capture);
            if (stderr_capture != NULL)
                fclose(stderr_capture);
            string_list_destroy(&arguments);
            string_list_destroy(&environment);
            return 0;
        }
        mutable_context->current_log_path = log_path;
    }
    clock_gettime(CLOCK_MONOTONIC, &command_start);
    getrusage(RUSAGE_CHILDREN, &usage_before);
    if (!cbs_emit_build_event(context, "command-begin", NULL, program, NULL,
                              0, 0, 0, 0)) {
        if (log_fd >= 0)
            close(log_fd);
        free(executable);
        free(program);
        if (capture != NULL)
            fclose(capture);
        if (stderr_capture != NULL)
            fclose(stderr_capture);
        string_list_destroy(&arguments);
        string_list_destroy(&environment);
        return 0;
    }
    string_list_terminate(&arguments);
    string_list_terminate(&environment);
    child = fork();
    if (child < 0) {
        snprintf(message, sizeof(message), "cannot create process; errno=%d",
                 errno);
        runtime_error(run, context, "CPDL-E4001", message);
        if (log_fd >= 0)
            close(log_fd);
        free(executable);
        free(program);
        if (capture != NULL)
            fclose(capture);
        if (stderr_capture != NULL)
            fclose(stderr_capture);
        string_list_destroy(&arguments);
        string_list_destroy(&environment);
        return 0;
    }
    interrupted = 0;
    active_child = child;
    {
        struct sigaction action, old_action;
        memset(&action, 0, sizeof(action));
        action.sa_handler = forward_interrupt;
        sigemptyset(&action.sa_mask);
        sigaction(SIGINT, &action, &old_action);
        if (child == 0) {
            setpgid(0, 0);
            if (!apply_child_limits(context, timeout_ms))
                _exit(125);
            if (chdir(context->working_directory) != 0)
                _exit(126);
            if (capture_stdout && dup2(fileno(capture), STDOUT_FILENO) < 0)
                _exit(126);
            if (capture_stderr &&
                dup2(fileno(stderr_capture), STDERR_FILENO) < 0)
                _exit(126);
            if (log_fd >= 0 && !capture_stderr &&
                dup2(log_fd, STDERR_FILENO) < 0)
                _exit(126);
            if (log_fd >= 0 && !capture_stdout &&
                dup2(log_fd, STDOUT_FILENO) < 0)
                _exit(126);
            /* Standard input is constructed too, and the reason is a measured
             * failure rather than tidiness: in a cixd build container fd 0 is
             * /dev/console, so a command that reads it blocks until the
             * daemon's stall watchdog kills the build -- a timeout that points
             * away from its cause.  /dev/null makes that an immediate EOF.  It
             * is also the reproducibility rule CBS already applies with
             * SOURCE_DATE_EPOCH: a build must not depend on what the parent
             * happened to have on fd 0.  Redirected rather than closed,
             * because a closed fd 0 is taken by the child's first open() and
             * anything assuming 0, 1 and 2 are open then misbehaves. */
            {
                int null_fd = open("/dev/null", O_RDONLY);
                if (null_fd < 0 || dup2(null_fd, STDIN_FILENO) < 0)
                    _exit(126);
            }
            close_inherited_descriptors();
            execve(executable, arguments.items, environment.items);
            _exit(127);
        }
        setpgid(child, child);
        wait_result = wait_for_child(child, timeout_ms, &status);
        sigaction(SIGINT, &old_action, NULL);
    }
    active_child = 0;
    if (log_fd >= 0) {
        close(log_fd);
        log_fd = -1;
    }
    getrusage(RUSAGE_CHILDREN, &usage_after);
    mutable_context->current_cpu_ms = usage_cpu_ms(&usage_after) -
                                      usage_cpu_ms(&usage_before);
    mutable_context->current_max_memory_bytes =
        (unsigned long long)usage_after.ru_maxrss * 1024ULL;
    clock_gettime(CLOCK_MONOTONIC, &command_end);
    command_event_status = wait_result == 1 && WIFEXITED(status) &&
                           WEXITSTATUS(status) == expected_status ? 0 : 1;
    /* Carry the command's own result as well as whether it met the recipe's
     * expectation: a command killed by a signal and one that exited 2 are the
     * same `status`, and a consumer reporting a failed build is asked which it
     * was.  Both values are in hand here. */
    /* `status` is reaped whenever wait_for_child did not fail, which includes
     * the timeout and interrupt paths where CBS itself sent the signal -- the
     * case a consumer most wants named.  Only a failed waitpid leaves it
     * meaningless. */
    command_exit_status =
        wait_result >= 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    command_signal =
        wait_result >= 0 && WIFSIGNALED(status) ? WTERMSIG(status) : 0;
    if (!cbs_emit_command_end(
            context, NULL, program,
            command_event_status == 0 ? NULL : "command failed",
            command_event_status, command_exit_status, command_signal,
            elapsed_milliseconds(&command_start, &command_end), 0, 0)) {
        if (capture != NULL)
            fclose(capture);
        if (stderr_capture != NULL)
            fclose(stderr_capture);
        free(executable);
        free(program);
        string_list_destroy(&arguments);
        string_list_destroy(&environment);
        return 0;
    }
    if ((capture_stdout &&
         !read_captured_stream(capture, output, &output_length, stdout_value,
                               "stdout", run, context)) ||
        (capture_stderr && !read_captured_stream(stderr_capture, stderr_output,
                                                  &stderr_output_length,
                                                  stderr_value, "stderr", run,
                                                  context)))
        goto capture_failure;
    if (capture_stdout)
        append_captured_log(log_path, output, output_length);
    if (capture_stderr)
        append_captured_log(log_path, stderr_output, stderr_output_length);
    if (stdout_file &&
        !write_captured_stream(stdout_file_logical, output, output_length,
                               "stdout", run, context))
        goto capture_failure;
    if (stderr_file &&
        !write_captured_stream(stderr_file_logical, stderr_output,
                               stderr_output_length, "stderr", run, context))
        goto capture_failure;
    if (capture)
        fclose(capture);
    if (stderr_capture)
        fclose(stderr_capture);
    mutable_context->current_log_path = NULL;
    mutable_context->current_arguments = NULL;
    mutable_context->current_environment_names = NULL;
    mutable_context->current_cpu_ms = 0;
    mutable_context->current_max_memory_bytes = 0;
    free(executable);
    free(program);
    string_list_destroy(&arguments);
    string_list_destroy(&environment);
    if (wait_result == 0) {
        runtime_error(run, context, "CPDL-E4003", "process timed out");
        return 0;
    }
    if (wait_result < 0) {
        snprintf(message, sizeof(message), "cannot wait for process; errno=%d",
                 errno);
        runtime_error(run, context, "CPDL-E4001", message);
        return 0;
    }
    if (WIFSIGNALED(status)) {
        snprintf(message, sizeof(message), "process terminated by signal %d",
                 WTERMSIG(status));
        runtime_error(run, context, "CPDL-E4002", message);
        return 0;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != expected_status) {
        snprintf(message, sizeof(message),
                 "process exited with status %d; expected %ld",
                 WIFEXITED(status) ? WEXITSTATUS(status) : -1, expected_status);
        runtime_error(run, context, "CPDL-E4001", message);
        return 0;
    }
    if (capture_stdout || capture_stderr) {
        for (index = 0; index < run->child_count; ++index) {
            const CbsNode *item = run->children[index];
            if (item->kind == CBS_NODE_RUN_STDOUT_ASSERT) {
                char *expected = cbs_resolve_value(item->value, item->flag,
                                                   context);
                const char *actual = item->stderr_stream ? stderr_output : output;
                int matched = strstr(actual, expected) != NULL;
                free(expected);
                if (matched)
                    continue;
                runtime_error(run, context, "CPDL-E4001",
                              item->stderr_stream ? "stderr assertion failed"
                                                   : "stdout assertion failed");
                return 0;
            }
            if (item->kind == CBS_NODE_RUN_STDOUT_BIND) {
                const char *actual = item->stderr_stream ? stderr_output : output;
                bind_captured_output((CbsExecutionContext *)(void *)context,
                                     item, actual);
            }
        }
    }
    return 1;

capture_failure:
    if (capture)
        fclose(capture);
    if (stderr_capture)
        fclose(stderr_capture);
    mutable_context->current_log_path = NULL;
    mutable_context->current_arguments = NULL;
    mutable_context->current_environment_names = NULL;
    free(executable);
    free(program);
    string_list_destroy(&arguments);
    string_list_destroy(&environment);
    return 0;
}
