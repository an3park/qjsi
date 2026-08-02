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
    bool synchronous;
    bool done;
    qjsi_status_t status;
    struct qjsi_task *next;
} qjsi_task_t;

typedef struct qjsi_timer qjsi_timer_t;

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
    bool ready;
    bool stopping;
    qjsi_status_t startup_status;
    char *last_exception;
    qjsi_runtime_config_t config;
    qjsi_module_loader_t module_loader;
    bool has_module_loader;
};

struct qjsi_value {
    qjsi_runtime_t *runtime;
    JSValue value;
    atomic_uint references;
};

qjsi_status_t qjsi_internal_dispatch(
    qjsi_runtime_t *runtime,
    qjsi_internal_task_fn function,
    void *data);

qjsi_value_t *qjsi_internal_wrap(qjsi_runtime_t *runtime, JSValue value);
JSValue qjsi_internal_duplicate(qjsi_value_t *value);
void qjsi_internal_capture_exception(qjsi_runtime_t *runtime);
void qjsi_internal_report_exception(qjsi_runtime_t *runtime);
void qjsi_internal_drain_jobs(qjsi_runtime_t *runtime);

qjsi_status_t qjsi_event_loop_install(qjsi_runtime_t *runtime);
void qjsi_event_loop_clear(qjsi_runtime_t *runtime);
int64_t qjsi_event_loop_next_deadline(qjsi_runtime_t *runtime);
void qjsi_event_loop_fire_due(qjsi_runtime_t *runtime);
int64_t qjsi_monotonic_milliseconds(void);

JSValue qjsi_internal_await(qjsi_runtime_t *runtime, JSValue value);
int qjsi_internal_set_import_meta(
    qjsi_runtime_t *runtime, JSValueConst module_value, bool is_main);
void qjsi_internal_clear_module_loader(qjsi_runtime_t *runtime);

#endif
