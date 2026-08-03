#include "qjsi/qjsi.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct cli_state {
    qjsi_runtime_t *runtime;
    int wake_read;
    int wake_write;
    char *base_dir;
} cli_state_t;

static void usage(const char *argv0) {
    fprintf(
        stderr,
        "Usage: %s [options] <script.js>\n"
        "       %s [options] -e <source>\n"
        "\n"
        "Options:\n"
        "  -e <source>   Evaluate source as a module\n"
        "  --script      Evaluate entry as a classic script\n"
        "  -h, --help    Show this help\n"
        "  -v, --version Show version\n",
        argv0,
        argv0);
}

static char *read_file(const char *path, size_t *out_length) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    long size = ftell(file);
    if (size < 0) {
        fclose(file);
        return NULL;
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    char *buffer = malloc((size_t)size + 1);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }
    size_t read = fread(buffer, 1, (size_t)size, file);
    fclose(file);
    if (read != (size_t)size) {
        free(buffer);
        return NULL;
    }
    buffer[size] = '\0';
    if (out_length != NULL) {
        *out_length = (size_t)size;
    }
    return buffer;
}

static char *dirname_copy(const char *path) {
    const char *slash = strrchr(path, '/');
    if (slash == NULL) {
        return strdup(".");
    }
    if (slash == path) {
        return strdup("/");
    }
    size_t length = (size_t)(slash - path);
    char *dir = malloc(length + 1);
    if (dir == NULL) {
        return NULL;
    }
    memcpy(dir, path, length);
    dir[length] = '\0';
    return dir;
}

static char *join_path(const char *base, const char *name) {
    if (name == NULL) {
        return NULL;
    }
    if (name[0] == '/') {
        return strdup(name);
    }
    if (base == NULL || base[0] == '\0' || strcmp(base, ".") == 0) {
        return strdup(name);
    }
    size_t base_len = strlen(base);
    size_t name_len = strlen(name);
    bool needs_slash = base[base_len - 1] != '/';
    char *path = malloc(base_len + (needs_slash ? 1 : 0) + name_len + 1);
    if (path == NULL) {
        return NULL;
    }
    memcpy(path, base, base_len);
    size_t offset = base_len;
    if (needs_slash) {
        path[offset++] = '/';
    }
    memcpy(path + offset, name, name_len + 1);
    return path;
}

static char *cli_load_module(
    qjsi_runtime_t *runtime,
    const char *module_name,
    size_t *out_length,
    void *user_data) {
    (void)runtime;
    cli_state_t *state = user_data;
    if (module_name == NULL) {
        return NULL;
    }

    /*
     * QuickJS normalizes ./ and ../ against the importer, often producing an
     * absolute path when the entry used realpath. Bare names are joined to the
     * CLI base directory.
     */
    char *path = NULL;
    if (module_name[0] == '/' ||
        strncmp(module_name, "./", 2) == 0 ||
        strncmp(module_name, "../", 3) == 0 ||
        strchr(module_name, '/') != NULL) {
        path = strdup(module_name);
    } else {
        path = join_path(state->base_dir, module_name);
    }
    if (path == NULL) {
        return NULL;
    }

    char resolved[PATH_MAX];
    const char *open_path = path;
    if (realpath(path, resolved) != NULL) {
        open_path = resolved;
    }

    char *source = read_file(open_path, out_length);
    free(path);
    return source;
}

static void cli_on_wake(
    qjsi_runtime_t *runtime, int64_t delay_ms, void *user_data) {
    (void)runtime;
    (void)delay_ms;
    cli_state_t *state = user_data;
    unsigned char byte = 1;
    ssize_t written = write(state->wake_write, &byte, 1);
    (void)written;
}

static void cli_drain_wake(cli_state_t *state) {
    unsigned char buffer[64];
    while (read(state->wake_read, buffer, sizeof(buffer)) > 0) {
    }
}

static qjsi_value_t *cli_console_write(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)runtime;
    (void)this_value;
    FILE *stream = user_data != NULL ? (FILE *)user_data : stdout;
    for (size_t index = 0; index < argc; index++) {
        if (index > 0) {
            fputc(' ', stream);
        }
        char *text = NULL;
        if (qjsi_to_string(argv[index], &text, NULL) != QJSI_OK || text == NULL) {
            fputs("[unprintable]", stream);
            continue;
        }
        fputs(text, stream);
        qjsi_string_free(text);
    }
    fputc('\n', stream);
    fflush(stream);
    return NULL;
}

static void cli_on_exception(
    qjsi_runtime_t *runtime, const char *message, void *user_data) {
    (void)runtime;
    (void)user_data;
    fprintf(
        stderr,
        "Unhandled exception: %s\n",
        message != NULL ? message : "(unknown)");
}

static int cli_install_console_method(
    qjsi_runtime_t *runtime,
    qjsi_value_t *console,
    const char *name,
    FILE *stream) {
    qjsi_value_t *fn = NULL;
    qjsi_status_t status = qjsi_new_host_function(
        runtime, name, 1, cli_console_write, stream, NULL, &fn);
    if (status != QJSI_OK) {
        return 1;
    }
    status = qjsi_set_property(console, name, fn);
    qjsi_value_release(fn);
    return status == QJSI_OK ? 0 : 1;
}

static int cli_install_console(qjsi_runtime_t *runtime) {
    qjsi_value_t *console = NULL;
    qjsi_status_t status = qjsi_new_object(runtime, &console);
    if (status != QJSI_OK) {
        return 1;
    }

    if (cli_install_console_method(runtime, console, "log", stdout) != 0 ||
        cli_install_console_method(runtime, console, "info", stdout) != 0 ||
        cli_install_console_method(runtime, console, "debug", stdout) != 0 ||
        cli_install_console_method(runtime, console, "warn", stderr) != 0 ||
        cli_install_console_method(runtime, console, "error", stderr) != 0) {
        qjsi_value_release(console);
        return 1;
    }

    status = qjsi_set_global(runtime, "console", console);
    qjsi_value_release(console);
    if (status != QJSI_OK) {
        return 1;
    }

    /* Keep print as a stdout alias for short scripts and samples. */
    qjsi_value_t *print_fn = NULL;
    status = qjsi_new_host_function(
        runtime, "print", 1, cli_console_write, stdout, NULL, &print_fn);
    if (status != QJSI_OK) {
        return 1;
    }
    status = qjsi_set_global(runtime, "print", print_fn);
    qjsi_value_release(print_fn);
    return status == QJSI_OK ? 0 : 1;
}

static int64_t cli_monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int cli_run_loop(cli_state_t *state) {
    for (;;) {
        if (qjsi_runtime_pump(state->runtime) != QJSI_OK) {
            return 1;
        }
        cli_drain_wake(state);

        if (!qjsi_runtime_has_pending_work(state->runtime)) {
            struct pollfd fd = {
                .fd = state->wake_read,
                .events = POLLIN,
            };
            int ready = poll(&fd, 1, 0);
            if (ready > 0) {
                continue;
            }
            if (!qjsi_runtime_has_pending_work(state->runtime)) {
                return 0;
            }
            continue;
        }

        int timeout_ms = 50;
        int64_t deadline = qjsi_runtime_next_deadline(state->runtime);
        if (deadline >= 0) {
            int64_t remaining = deadline - cli_monotonic_ms();
            if (remaining < 0) {
                remaining = 0;
            }
            if (remaining > INT_MAX) {
                remaining = INT_MAX;
            }
            timeout_ms = (int)remaining;
        }

        struct pollfd fd = {
            .fd = state->wake_read,
            .events = POLLIN,
        };
        poll(&fd, 1, timeout_ms);
    }
}

int main(int argc, char **argv) {
    const char *eval_source = NULL;
    const char *script_path = NULL;
    bool force_script = false;

    for (int index = 1; index < argc; index++) {
        const char *arg = argv[index];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            usage(argv[0]);
            return 0;
        }
        if (strcmp(arg, "-v") == 0 || strcmp(arg, "--version") == 0) {
            puts(qjsi_version_string());
            return 0;
        }
        if (strcmp(arg, "--script") == 0) {
            force_script = true;
            continue;
        }
        if (strcmp(arg, "-e") == 0) {
            if (index + 1 >= argc) {
                fprintf(stderr, "missing argument for -e\n");
                return 2;
            }
            eval_source = argv[++index];
            continue;
        }
        if (arg[0] == '-') {
            fprintf(stderr, "unknown option: %s\n", arg);
            usage(argv[0]);
            return 2;
        }
        if (script_path != NULL) {
            fprintf(stderr, "unexpected argument: %s\n", arg);
            return 2;
        }
        script_path = arg;
    }

    if ((eval_source == NULL) == (script_path == NULL)) {
        usage(argv[0]);
        return 2;
    }

    cli_state_t state = {
        .wake_read = -1,
        .wake_write = -1,
    };
    int pipes[2];
    if (pipe(pipes) != 0) {
        perror("pipe");
        return 1;
    }
    state.wake_read = pipes[0];
    state.wake_write = pipes[1];
    fcntl(state.wake_read, F_SETFL, O_NONBLOCK);
    fcntl(state.wake_write, F_SETFL, O_NONBLOCK);

    char *owned_source = NULL;
    const char *source = eval_source;
    const char *filename = "<eval>";
    char resolved_script[PATH_MAX];

    if (script_path != NULL) {
        if (realpath(script_path, resolved_script) == NULL) {
            fprintf(
                stderr, "cannot open %s: %s\n", script_path, strerror(errno));
            return 1;
        }
        filename = resolved_script;
        state.base_dir = dirname_copy(resolved_script);
        owned_source = read_file(resolved_script, NULL);
        if (owned_source == NULL) {
            fprintf(stderr, "cannot read %s\n", resolved_script);
            free(state.base_dir);
            return 1;
        }
        source = owned_source;
    } else {
        char cwd[PATH_MAX];
        if (getcwd(cwd, sizeof(cwd)) == NULL) {
            perror("getcwd");
            return 1;
        }
        state.base_dir = strdup(cwd);
    }
    if (state.base_dir == NULL) {
        free(owned_source);
        return 1;
    }

    qjsi_runtime_config_t config = {
        .memory_limit_bytes = 64 * 1024 * 1024,
        .max_stack_bytes = 1024 * 1024,
        .threading_mode = QJSI_THREADING_CURRENT,
        .on_wake = cli_on_wake,
        .load_module = cli_load_module,
        .on_unhandled_exception = cli_on_exception,
        .user_data = &state,
    };

    qjsi_status_t status = qjsi_runtime_create(&config, &state.runtime);
    if (status != QJSI_OK) {
        fprintf(
            stderr,
            "runtime create failed: %s\n",
            qjsi_status_string(status));
        free(owned_source);
        free(state.base_dir);
        close(state.wake_read);
        close(state.wake_write);
        return 1;
    }

    if (cli_install_console(state.runtime) != 0) {
        fprintf(stderr, "failed to install console\n");
        qjsi_runtime_destroy(state.runtime);
        free(owned_source);
        free(state.base_dir);
        close(state.wake_read);
        close(state.wake_write);
        return 1;
    }

    if (force_script) {
        status = qjsi_eval(state.runtime, source, filename, NULL);
    } else {
        status = qjsi_eval_module(state.runtime, source, filename, true, NULL);
    }
    free(owned_source);
    owned_source = NULL;
    if (status != QJSI_OK) {
        const char *message = qjsi_last_exception(state.runtime);
        fprintf(
            stderr,
            "%s\n",
            message != NULL ? message : qjsi_status_string(status));
        qjsi_runtime_destroy(state.runtime);
        free(state.base_dir);
        close(state.wake_read);
        close(state.wake_write);
        return 1;
    }

    int exit_code = cli_run_loop(&state);
    qjsi_runtime_destroy(state.runtime);
    free(state.base_dir);
    close(state.wake_read);
    close(state.wake_write);
    return exit_code;
}
