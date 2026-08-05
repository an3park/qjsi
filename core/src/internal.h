#ifndef QJSI_INTERNAL_H
#define QJSI_INTERNAL_H

#include "qjsi/qjsi.h"

#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

#include "quickjs.h"

typedef qjsi_status_t (*qjsi_internal_task_fn)(qjsi_runtime_t *runtime, void *data);

typedef struct qjsi_task {
    qjsi_internal_task_fn function;
    void *data;
    void (*destroy_data)(void *data);
    void (*cancel_data)(void *data);
    bool synchronous;
    bool done;
    qjsi_status_t status;
    struct qjsi_task *next;
} qjsi_task_t;

typedef struct qjsi_timer qjsi_timer_t;
typedef struct qjsi_worker qjsi_worker_t;
typedef struct qjsi_native_module_entry qjsi_native_module_entry_t;

struct qjsi_native_module_entry {
    char *name;
    qjsi_native_module_populate_fn populate_internals;
    char *bootstrap_js;
    void *user_data;
    qjsi_host_object_finalize_fn finalize;
    bool owns_finalize;
    bool has_exports;
    JSValue exports;
    void *bridge_live;
    void (*bridge_live_free)(qjsi_runtime_t *runtime, void *live);
    struct qjsi_native_module_entry *next;
};

struct qjsi_runtime {
    JSRuntime *js_runtime;
    JSContext *context;
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    qjsi_task_t *tasks_head;
    qjsi_task_t *tasks_tail;
    qjsi_timer_t *timers;
    qjsi_timer_t *active_timer;
    uint32_t next_timer_id;
    JSClassID host_function_class;
    JSClassID host_object_class;
    JSClassID worker_class;
    qjsi_worker_t *workers;
    qjsi_worker_t *worker_scope;
    uint32_t worker_count;
    uint32_t next_worker_id;
    unsigned turn_depth;
    bool thread_started;
    bool ready;
    atomic_bool stopping;
    qjsi_status_t startup_status;
    char *last_exception;
    char *script_or_module_name;
    qjsi_runtime_config_t config;
    qjsi_native_module_entry_t *native_modules;
};

JSValue qjsi_internal_await(qjsi_runtime_t *runtime, JSValue value);
int qjsi_internal_set_import_meta(
    JSContext *context,
    JSValueConst module_value,
    bool use_realpath,
    bool is_main);
void qjsi_internal_set_script_name(qjsi_runtime_t *runtime, const char *name);

struct qjsi_value {
    qjsi_runtime_t *runtime;
    JSValue value;
    atomic_uint references;
};

qjsi_status_t qjsi_internal_dispatch(
    qjsi_runtime_t *runtime,
    qjsi_internal_task_fn function,
    void *data);
qjsi_status_t qjsi_internal_post(
    qjsi_runtime_t *runtime,
    qjsi_internal_task_fn function,
    void *data,
    void (*destroy_data)(void *data),
    void (*cancel_data)(void *data));

qjsi_value_t *qjsi_internal_wrap(qjsi_runtime_t *runtime, JSValue value);
JSValue qjsi_internal_duplicate(qjsi_value_t *value);
void qjsi_internal_capture_exception(qjsi_runtime_t *runtime);
void qjsi_internal_report_exception(qjsi_runtime_t *runtime);
void qjsi_internal_drain_jobs(qjsi_runtime_t *runtime);
void qjsi_internal_notify_wake(qjsi_runtime_t *runtime, int64_t delay_ms);
void qjsi_internal_request_stop(qjsi_runtime_t *runtime);

qjsi_status_t qjsi_event_loop_install(qjsi_runtime_t *runtime);
void qjsi_event_loop_clear(qjsi_runtime_t *runtime);
int64_t qjsi_event_loop_next_deadline(qjsi_runtime_t *runtime);
void qjsi_event_loop_fire_due(qjsi_runtime_t *runtime);
int64_t qjsi_monotonic_milliseconds(void);

qjsi_status_t qjsi_workers_install(qjsi_runtime_t *runtime);
void qjsi_workers_shutdown(qjsi_runtime_t *runtime);
void qjsi_workers_report_exception(qjsi_runtime_t *runtime, const char *message);

qjsi_status_t qjsi_native_modules_install(qjsi_runtime_t *runtime);
void qjsi_native_modules_cleanup(qjsi_runtime_t *runtime);
qjsi_status_t qjsi_native_modules_inherit(
    qjsi_runtime_t *child, const qjsi_runtime_t *parent);
qjsi_status_t qjsi_native_module_run_bootstrap(
    qjsi_runtime_t *runtime,
    JSValue internals,
    const char *filename,
    const char *bootstrap_js,
    JSValue *out_result);
qjsi_native_module_entry_t *qjsi_native_module_find_entry(
    qjsi_runtime_t *runtime, const char *name);
qjsi_status_t qjsi_console_install(qjsi_runtime_t *runtime);

#endif
