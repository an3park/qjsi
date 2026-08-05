#include "qjsi_console.h"

#include <stdio.h>

static qjsi_value_t *qjsi_console_write(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)runtime;
    (void)this_value;
    (void)user_data;
    int32_t fd = 1;
    if (argc >= 1) {
        double number = 0;
        if (qjsi_to_number(argv[0], &number) != QJSI_OK) {
            return NULL;
        }
        fd = (int32_t)number;
    }
    FILE *stream = fd == 2 ? stderr : stdout;
    if (argc >= 2) {
        char *text = NULL;
        if (qjsi_to_string(argv[1], &text, NULL) != QJSI_OK) {
            return NULL;
        }
        fputs(text, stream);
        qjsi_string_free(text);
    }
    fputc('\n', stream);
    fflush(stream);
    return NULL;
}

static qjsi_status_t qjsi_console_populate(
    qjsi_runtime_t *runtime,
    qjsi_value_t *exports,
    void *user_data) {
    (void)user_data;
    qjsi_value_t *write = NULL;
    qjsi_status_t status = qjsi_new_host_function(
        runtime, "write", 2, qjsi_console_write, NULL, NULL, &write);
    if (status != QJSI_OK) {
        return status;
    }
    status = qjsi_set_property(exports, "write", write);
    qjsi_value_release(write);
    return status;
}

qjsi_status_t qjsi_console_install(qjsi_runtime_t *runtime) {
    qjsi_native_module_def_t def = {
        .name = "console",
        .populate = qjsi_console_populate,
    };
    return qjsi_runtime_register_native_module(runtime, &def);
}
