#ifndef QJSI_H
#define QJSI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  if defined(QJSI_BUILDING_LIBRARY)
#    define QJSI_API __declspec(dllexport)
#  else
#    define QJSI_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define QJSI_API __attribute__((visibility("default")))
#else
#  define QJSI_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define QJSI_VERSION_MAJOR 0
#define QJSI_VERSION_MINOR 1
#define QJSI_VERSION_PATCH 0

typedef struct qjsi_runtime qjsi_runtime_t;
typedef struct qjsi_value qjsi_value_t;

typedef enum qjsi_status {
    QJSI_OK = 0,
    QJSI_ERROR_INVALID_ARGUMENT,
    QJSI_ERROR_OUT_OF_MEMORY,
    QJSI_ERROR_JS_EXCEPTION,
    QJSI_ERROR_RUNTIME_STOPPED,
    QJSI_ERROR_TYPE
} qjsi_status_t;

typedef enum qjsi_value_type {
    QJSI_TYPE_UNDEFINED = 0,
    QJSI_TYPE_NULL,
    QJSI_TYPE_BOOL,
    QJSI_TYPE_NUMBER,
    QJSI_TYPE_STRING,
    QJSI_TYPE_OBJECT,
    QJSI_TYPE_FUNCTION
} qjsi_value_type_t;

typedef void (*qjsi_unhandled_exception_fn)(
    qjsi_runtime_t *runtime,
    const char *message,
    void *user_data);

typedef struct qjsi_runtime_config {
    size_t memory_limit_bytes;
    size_t max_stack_bytes;
    qjsi_unhandled_exception_fn on_unhandled_exception;
    void *user_data;
} qjsi_runtime_config_t;

/*
 * Host callbacks run on the runtime's JS thread. Ownership of a returned value
 * transfers to QJSI. Retain a borrowed argument before returning it. Return
 * NULL to produce JavaScript undefined.
 */
typedef qjsi_value_t *(*qjsi_host_function_fn)(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data);

typedef qjsi_value_t *(*qjsi_host_object_get_fn)(
    qjsi_runtime_t *runtime,
    const char *property,
    void *user_data);

typedef bool (*qjsi_host_object_set_fn)(
    qjsi_runtime_t *runtime,
    const char *property,
    qjsi_value_t *value,
    void *user_data);

typedef void (*qjsi_host_object_finalize_fn)(void *user_data);

typedef struct qjsi_host_object_callbacks {
    qjsi_host_object_get_fn get;
    qjsi_host_object_set_fn set;
    qjsi_host_object_finalize_fn finalize;
} qjsi_host_object_callbacks_t;

typedef void (*qjsi_task_fn)(qjsi_runtime_t *runtime, void *user_data);

QJSI_API const char *qjsi_version_string(void);
QJSI_API const char *qjsi_status_string(qjsi_status_t status);

QJSI_API qjsi_status_t qjsi_runtime_create(
    const qjsi_runtime_config_t *config,
    qjsi_runtime_t **out_runtime);
QJSI_API void qjsi_runtime_destroy(qjsi_runtime_t *runtime);
QJSI_API bool qjsi_runtime_is_js_thread(qjsi_runtime_t *runtime);
QJSI_API qjsi_status_t qjsi_runtime_post(
    qjsi_runtime_t *runtime,
    qjsi_task_fn task,
    void *user_data);

QJSI_API qjsi_status_t qjsi_eval(
    qjsi_runtime_t *runtime,
    const char *source,
    const char *filename,
    qjsi_value_t **out_value);

/*
 * Module loader callbacks run on the JS thread. normalize may be NULL to use
 * QuickJS path normalization. load must produce a newly allocated UTF-8 source
 * buffer that QJSI frees with free(). Set *out_length to the byte length, or
 * leave it unchanged to use strlen(out_source).
 */
typedef qjsi_status_t (*qjsi_module_normalize_fn)(
    qjsi_runtime_t *runtime,
    const char *base_name,
    const char *module_name,
    char **out_normalized,
    void *user_data);

typedef qjsi_status_t (*qjsi_module_load_fn)(
    qjsi_runtime_t *runtime,
    const char *module_name,
    char **out_source,
    size_t *out_length,
    void *user_data);

typedef struct qjsi_module_loader {
    qjsi_module_normalize_fn normalize;
    qjsi_module_load_fn load;
    void *user_data;
    qjsi_host_object_finalize_fn finalize;
} qjsi_module_loader_t;

/* Install or replace the module loader. Pass NULL to clear it. */
QJSI_API qjsi_status_t qjsi_runtime_set_module_loader(
    qjsi_runtime_t *runtime,
    const qjsi_module_loader_t *loader);

/*
 * Evaluate source as an ES module, await top-level evaluation, and return the
 * module namespace object. Static and dynamic imports use the installed loader.
 */
QJSI_API qjsi_status_t qjsi_eval_module(
    qjsi_runtime_t *runtime,
    const char *source,
    const char *filename,
    qjsi_value_t **out_value);

/*
 * Load and evaluate a module by specifier through the installed loader, then
 * return its namespace. Requires a module loader.
 */
QJSI_API qjsi_status_t qjsi_import_module(
    qjsi_runtime_t *runtime,
    const char *module_name,
    qjsi_value_t **out_value);

QJSI_API qjsi_value_t *qjsi_value_retain(qjsi_value_t *value);
QJSI_API void qjsi_value_release(qjsi_value_t *value);
QJSI_API qjsi_value_type_t qjsi_value_type(qjsi_value_t *value);
QJSI_API qjsi_runtime_t *qjsi_value_runtime(qjsi_value_t *value);

QJSI_API qjsi_status_t qjsi_new_undefined(
    qjsi_runtime_t *runtime, qjsi_value_t **out_value);
QJSI_API qjsi_status_t qjsi_new_null(
    qjsi_runtime_t *runtime, qjsi_value_t **out_value);
QJSI_API qjsi_status_t qjsi_new_bool(
    qjsi_runtime_t *runtime, bool input, qjsi_value_t **out_value);
QJSI_API qjsi_status_t qjsi_new_number(
    qjsi_runtime_t *runtime, double input, qjsi_value_t **out_value);
QJSI_API qjsi_status_t qjsi_new_string(
    qjsi_runtime_t *runtime, const char *input, qjsi_value_t **out_value);
QJSI_API qjsi_status_t qjsi_new_object(
    qjsi_runtime_t *runtime, qjsi_value_t **out_value);

QJSI_API qjsi_status_t qjsi_to_bool(qjsi_value_t *value, bool *out_value);
QJSI_API qjsi_status_t qjsi_to_number(qjsi_value_t *value, double *out_value);
QJSI_API qjsi_status_t qjsi_to_string(
    qjsi_value_t *value, char **out_utf8, size_t *out_length);
QJSI_API void qjsi_string_free(char *string);

QJSI_API qjsi_status_t qjsi_get_global(
    qjsi_runtime_t *runtime, const char *name, qjsi_value_t **out_value);
QJSI_API qjsi_status_t qjsi_set_global(
    qjsi_runtime_t *runtime, const char *name, qjsi_value_t *value);
QJSI_API qjsi_status_t qjsi_get_property(
    qjsi_value_t *object, const char *name, qjsi_value_t **out_value);
QJSI_API qjsi_status_t qjsi_set_property(
    qjsi_value_t *object, const char *name, qjsi_value_t *value);

QJSI_API qjsi_status_t qjsi_call(
    qjsi_value_t *function,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    qjsi_value_t **out_value);

QJSI_API qjsi_status_t qjsi_new_host_function(
    qjsi_runtime_t *runtime,
    const char *name,
    int32_t length,
    qjsi_host_function_fn callback,
    void *user_data,
    qjsi_host_object_finalize_fn finalize,
    qjsi_value_t **out_value);

QJSI_API qjsi_status_t qjsi_new_host_object(
    qjsi_runtime_t *runtime,
    const qjsi_host_object_callbacks_t *callbacks,
    void *user_data,
    qjsi_value_t **out_value);

QJSI_API const char *qjsi_last_exception(qjsi_runtime_t *runtime);

#ifdef __cplusplus
}
#endif

#endif
