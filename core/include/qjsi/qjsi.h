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
typedef struct qjsi_worker_script_request qjsi_worker_script_request_t;
typedef struct qjsi_native_module qjsi_native_module_t;
typedef struct qjsi_native_deferred qjsi_native_deferred_t;

typedef enum qjsi_status {
    QJSI_OK = 0,
    QJSI_ERROR_INVALID_ARGUMENT,
    QJSI_ERROR_OUT_OF_MEMORY,
    QJSI_ERROR_JS_EXCEPTION,
    QJSI_ERROR_RUNTIME_STOPPED,
    QJSI_ERROR_TYPE,
    QJSI_ERROR_WRONG_THREAD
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

typedef enum qjsi_threading_mode {
    QJSI_THREADING_CURRENT = 0,
    QJSI_THREADING_DEDICATED
} qjsi_threading_mode_t;

/*
 * Requests that the owner thread pump the runtime. delay_ms is zero for
 * immediately queued work and positive for the next timer deadline. The
 * callback may run on any posting thread, must be thread-safe, and must
 * schedule rather than re-enter or destroy the runtime.
 */
typedef void (*qjsi_wake_fn)(
    qjsi_runtime_t *runtime,
    int64_t delay_ms,
    void *user_data);

/*
 * Starts resolving a Worker script specifier. `new Worker(...)` returns the
 * Worker object immediately. Call qjsi_worker_script_request_resolve or
 * qjsi_worker_script_request_reject exactly once, synchronously from this
 * callback or later from any thread. Failures are delivered to Worker.onerror.
 * The callback may run on a dedicated worker thread for nested workers.
 */
typedef void (*qjsi_worker_script_resolver_fn)(
    qjsi_runtime_t *runtime,
    const char *specifier,
    qjsi_worker_script_request_t *request,
    void *user_data);

/*
 * Loads an ES module by normalized name. Return malloc'd UTF-8 source that
 * QJSI frees after compile, or NULL on failure. Set *out_length to the byte
 * length, or 0 to use strlen. The callback may run while resolving static or
 * dynamic import() and while starting module workers.
 */
typedef char *(*qjsi_module_loader_fn)(
    qjsi_runtime_t *runtime,
    const char *module_name,
    size_t *out_length,
    void *user_data);

typedef struct qjsi_runtime_config {
    size_t memory_limit_bytes;
    size_t max_stack_bytes;
    qjsi_unhandled_exception_fn on_unhandled_exception;
    qjsi_threading_mode_t threading_mode;
    qjsi_wake_fn on_wake;
    qjsi_worker_script_resolver_fn resolve_worker_script;
    qjsi_module_loader_fn load_module;
    uint32_t max_workers;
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

/*
 * Native modules are C-only. Call qjsi_native_modules_install after create to
 * expose globalThis.loadNativeModule (does not load .js). Register per runtime
 * with qjsi_runtime_register_native_module (or qjsi_native_module_create).
 * Activation via loadNativeModule(name) / qjsi_runtime_load_native_module
 * returns a cached exports object filled by populate — the minimal privileged
 * host API, not a JS wrapper. Ergonomic wrappers belong in importable .js
 * files. finalize runs on runtime destroy for modules registered on that
 * runtime (not for copies inherited by Worker children).
 */
typedef qjsi_status_t (*qjsi_native_module_populate_fn)(
    qjsi_runtime_t *runtime,
    qjsi_value_t *exports,
    void *user_data);

typedef struct qjsi_native_module_def {
    const char *name;
    qjsi_native_module_populate_fn populate; /* NULL → empty exports object */
    void *user_data;
    qjsi_host_object_finalize_fn finalize;
} qjsi_native_module_def_t;

/*
 * High-level bidirectional native modules. create() registers name for
 * loadNativeModule. export_* / on must run before the first loadNativeModule
 * for that name. Raw exports: host slots plus __addListener, __removeListener,
 * __emitToNative, __exportJs. Import modules/native-module/native-module.js for
 * addListener / emit / export wrappers. Async host exports become Promises;
 * call_async unwraps JS Promises.
 */
typedef void (*qjsi_native_event_fn)(
    qjsi_runtime_t *runtime,
    qjsi_native_module_t *module,
    const char *event,
    qjsi_value_t *payload,
    void *user_data);

typedef void (*qjsi_native_async_fn)(
    qjsi_runtime_t *runtime,
    qjsi_native_module_t *module,
    size_t argc,
    qjsi_value_t *const *argv,
    qjsi_native_deferred_t *deferred,
    void *user_data);

typedef void (*qjsi_native_async_result_fn)(
    qjsi_runtime_t *runtime,
    qjsi_native_module_t *module,
    qjsi_value_t *value,
    const char *error,
    void *user_data);

QJSI_API const char *qjsi_version_string(void);
QJSI_API const char *qjsi_status_string(qjsi_status_t status);

QJSI_API qjsi_status_t qjsi_runtime_create(
    const qjsi_runtime_config_t *config,
    qjsi_runtime_t **out_runtime);
QJSI_API void qjsi_runtime_destroy(qjsi_runtime_t *runtime);
QJSI_API bool qjsi_runtime_is_js_thread(qjsi_runtime_t *runtime);
QJSI_API qjsi_status_t qjsi_runtime_pump(qjsi_runtime_t *runtime);
/* Returns an absolute monotonic deadline in milliseconds, or -1. */
QJSI_API int64_t qjsi_runtime_next_deadline(qjsi_runtime_t *runtime);
/*
 * True while timers, promise jobs, queued native tasks, or child Workers may
 * still produce work. Embedders can pump until this returns false.
 */
QJSI_API bool qjsi_runtime_has_pending_work(qjsi_runtime_t *runtime);
QJSI_API qjsi_status_t qjsi_runtime_post(
    qjsi_runtime_t *runtime,
    qjsi_task_fn task,
    void *user_data);

/*
 * Completes an outstanding Worker script request. Both functions are
 * thread-safe and become no-ops after the first settle or Worker.terminate().
 * `source` is copied; `length` may be zero to use strlen(source).
 */
QJSI_API void qjsi_worker_script_request_resolve(
    qjsi_worker_script_request_t *request,
    const char *source,
    size_t length);
QJSI_API void qjsi_worker_script_request_reject(
    qjsi_worker_script_request_t *request,
    const char *message);

QJSI_API qjsi_status_t qjsi_eval(
    qjsi_runtime_t *runtime,
    const char *source,
    const char *filename,
    qjsi_value_t **out_value);

/*
 * Compiles and evaluates `source` as an ES module named `filename`. Requires
 * config.load_module for any import dependencies. Top-level await is drained
 * before returning. `is_main` sets import.meta.main.
 */
QJSI_API qjsi_status_t qjsi_eval_module(
    qjsi_runtime_t *runtime,
    const char *source,
    const char *filename,
    bool is_main,
    qjsi_value_t **out_value);

/*
 * Installs globalThis.loadNativeModule. Call after qjsi_runtime_create before
 * any JS that activates native modules. Does not load or evaluate .js files;
 * wrappers are imported explicitly by user code. Idempotent.
 */
QJSI_API qjsi_status_t qjsi_native_modules_install(qjsi_runtime_t *runtime);

/*
 * Register or replace an external native module on this runtime. Replacing a
 * name drops any cached loadNativeModule exports for that name.
 */
QJSI_API qjsi_status_t qjsi_runtime_register_native_module(
    qjsi_runtime_t *runtime,
    const qjsi_native_module_def_t *def);

/*
 * Activate (or return cached) native module exports. out_exports may be NULL
 * when only activation/caching is needed.
 */
QJSI_API qjsi_status_t qjsi_runtime_load_native_module(
    qjsi_runtime_t *runtime,
    const char *name,
    qjsi_value_t **out_exports);

QJSI_API qjsi_status_t qjsi_native_module_create(
    qjsi_runtime_t *runtime,
    const char *name,
    qjsi_native_module_t **out_module);
QJSI_API qjsi_status_t qjsi_native_module_export_value(
    qjsi_native_module_t *module,
    const char *name,
    qjsi_value_t *value);
QJSI_API qjsi_status_t qjsi_native_module_export_function(
    qjsi_native_module_t *module,
    const char *name,
    int32_t length,
    qjsi_host_function_fn callback,
    void *user_data,
    qjsi_host_object_finalize_fn finalize);
QJSI_API qjsi_status_t qjsi_native_module_export_async(
    qjsi_native_module_t *module,
    const char *name,
    int32_t length,
    qjsi_native_async_fn callback,
    void *user_data,
    qjsi_host_object_finalize_fn finalize);
QJSI_API qjsi_status_t qjsi_native_module_on(
    qjsi_native_module_t *module,
    const char *event,
    qjsi_native_event_fn callback,
    void *user_data,
    qjsi_host_object_finalize_fn finalize);
QJSI_API qjsi_status_t qjsi_native_module_emit(
    qjsi_native_module_t *module,
    const char *event,
    qjsi_value_t *payload);
QJSI_API qjsi_status_t qjsi_native_module_call(
    qjsi_native_module_t *module,
    const char *name,
    size_t argc,
    qjsi_value_t *const *argv,
    qjsi_value_t **out_value);
QJSI_API qjsi_status_t qjsi_native_module_call_async(
    qjsi_native_module_t *module,
    const char *name,
    size_t argc,
    qjsi_value_t *const *argv,
    qjsi_native_async_result_fn callback,
    void *user_data);
QJSI_API qjsi_status_t qjsi_native_deferred_resolve(
    qjsi_native_deferred_t *deferred,
    qjsi_value_t *value);
QJSI_API qjsi_status_t qjsi_native_deferred_reject(
    qjsi_native_deferred_t *deferred,
    const char *message);
QJSI_API void qjsi_native_module_release(qjsi_native_module_t *module);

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
