#include "internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct qjsi_host_function_state {
    qjsi_runtime_t *runtime;
    qjsi_host_function_fn callback;
    qjsi_host_object_finalize_fn finalize;
    void *user_data;
} qjsi_host_function_state_t;

typedef struct qjsi_host_object_state {
    qjsi_runtime_t *runtime;
    qjsi_host_object_callbacks_t callbacks;
    void *user_data;
} qjsi_host_object_state_t;

static JSValue qjsi_host_function_call(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv,
    int magic,
    JSValue *function_data);
static void qjsi_host_function_finalizer(JSRuntime *runtime, JSValueConst value);
static void qjsi_host_object_finalizer(JSRuntime *runtime, JSValueConst value);
static JSValue qjsi_host_object_get(
    JSContext *context,
    JSValueConst object,
    JSAtom atom,
    JSValueConst receiver);
static int qjsi_host_object_set(
    JSContext *context,
    JSValueConst object,
    JSAtom atom,
    JSValueConst value,
    JSValueConst receiver,
    int flags);

static JSClassExoticMethods qjsi_host_object_exotic = {
    .get_property = qjsi_host_object_get,
    .set_property = qjsi_host_object_set,
};

static const JSClassDef qjsi_host_function_class_definition = {
    .class_name = "QJSIHostFunctionData",
    .finalizer = qjsi_host_function_finalizer,
};

static JSClassDef qjsi_host_object_class_definition = {
    .class_name = "QJSIHostObject",
    .finalizer = qjsi_host_object_finalizer,
    .exotic = &qjsi_host_object_exotic,
};

void qjsi_internal_set_script_name(qjsi_runtime_t *runtime, const char *name) {
    if (runtime == NULL) {
        return;
    }
    free(runtime->script_or_module_name);
    runtime->script_or_module_name = NULL;
    if (name != NULL) {
        runtime->script_or_module_name = strdup(name);
    }
}

int qjsi_internal_set_import_meta(
    JSContext *context,
    JSValueConst module_value,
    bool use_realpath,
    bool is_main) {
    if (!JS_IsModule(module_value)) {
        return -1;
    }
    JSModuleDef *module = JS_VALUE_GET_PTR(module_value);
    JSAtom module_name_atom = JS_GetModuleName(context, module);
    const char *module_name = JS_AtomToCString(context, module_name_atom);
    JS_FreeAtom(context, module_name_atom);
    if (module_name == NULL) {
        return -1;
    }

    char url[PATH_MAX + 16];
    if (strchr(module_name, ':') != NULL) {
        if (snprintf(url, sizeof(url), "%s", module_name) >= (int)sizeof(url)) {
            JS_FreeCString(context, module_name);
            JS_ThrowTypeError(context, "module name too long");
            return -1;
        }
    } else {
        strcpy(url, "file://");
        if (use_realpath) {
            if (realpath(module_name, url + strlen(url)) == NULL) {
                if (snprintf(
                        url,
                        sizeof(url),
                        "file://%s",
                        module_name) >= (int)sizeof(url)) {
                    JS_FreeCString(context, module_name);
                    JS_ThrowTypeError(context, "module name too long");
                    return -1;
                }
            }
        } else if (snprintf(
                       url, sizeof(url), "file://%s", module_name) >=
                   (int)sizeof(url)) {
            JS_FreeCString(context, module_name);
            JS_ThrowTypeError(context, "module name too long");
            return -1;
        }
    }
    JS_FreeCString(context, module_name);

    JSValue meta = JS_GetImportMeta(context, module);
    if (JS_IsException(meta)) {
        return -1;
    }
    JS_DefinePropertyValueStr(
        context, meta, "url", JS_NewString(context, url), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(
        context, meta, "main", JS_NewBool(context, is_main), JS_PROP_C_W_E);
    JS_FreeValue(context, meta);
    return 0;
}

static bool qjsi_runtime_run_one_turn(qjsi_runtime_t *runtime);
static struct timespec qjsi_wait_deadline(int64_t monotonic_deadline);

JSValue qjsi_internal_await(qjsi_runtime_t *runtime, JSValue value) {
    for (;;) {
        JSPromiseStateEnum state = JS_PromiseState(runtime->context, value);
        if (state == JS_PROMISE_FULFILLED) {
            JSValue result = JS_PromiseResult(runtime->context, value);
            JS_FreeValue(runtime->context, value);
            return result;
        }
        if (state == JS_PROMISE_REJECTED) {
            JSValue result = JS_Throw(
                runtime->context, JS_PromiseResult(runtime->context, value));
            JS_FreeValue(runtime->context, value);
            return result;
        }
        if (state != JS_PROMISE_PENDING) {
            return value;
        }

        /*
         * Drain posted tasks (Worker deliveries, settles, etc.) while blocked
         * on a promise. Without this, top-level await only observes Worker
         * messages after the module finishes.
         */
        pthread_mutex_lock(&runtime->mutex);
        bool has_tasks = runtime->tasks_head != NULL;
        pthread_mutex_unlock(&runtime->mutex);
        if (has_tasks) {
            qjsi_runtime_run_one_turn(runtime);
            continue;
        }

        qjsi_event_loop_fire_due(runtime);
        JSContext *job_context = NULL;
        int err = JS_ExecutePendingJob(runtime->js_runtime, &job_context);
        if (err < 0) {
            qjsi_internal_report_exception(runtime);
        } else if (err == 0) {
            int64_t deadline = qjsi_event_loop_next_deadline(runtime);
            int64_t now = qjsi_monotonic_milliseconds();
            if (deadline >= 0 && deadline <= now) {
                continue;
            }
            pthread_mutex_lock(&runtime->mutex);
            if (runtime->tasks_head != NULL) {
                pthread_mutex_unlock(&runtime->mutex);
                continue;
            }
            if (deadline >= 0) {
                struct timespec wait_until = qjsi_wait_deadline(deadline);
                pthread_cond_timedwait(
                    &runtime->condition, &runtime->mutex, &wait_until);
            } else {
                struct timespec wait_until = qjsi_wait_deadline(now + 1);
                pthread_cond_timedwait(
                    &runtime->condition, &runtime->mutex, &wait_until);
            }
            pthread_mutex_unlock(&runtime->mutex);
        }
    }
}

static JSModuleDef *qjsi_module_loader_bridge(
    JSContext *context,
    const char *module_name,
    void *opaque,
    JSValueConst attributes) {
    (void)opaque;
    (void)attributes;
    qjsi_runtime_t *runtime = JS_GetContextOpaque(context);
    if (runtime == NULL || runtime->config.load_module == NULL ||
        module_name == NULL) {
        JS_ThrowReferenceError(
            context, "could not load module '%s'", module_name);
        return NULL;
    }

    size_t length = 0;
    char *source = runtime->config.load_module(
        runtime, module_name, &length, runtime->config.user_data);
    if (source == NULL) {
        JS_ThrowReferenceError(
            context, "could not load module '%s'", module_name);
        return NULL;
    }
    if (length == 0) {
        length = strlen(source);
    }

    JSValue compiled = JS_Eval(
        context,
        source,
        length,
        module_name,
        JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    free(source);
    if (JS_IsException(compiled)) {
        return NULL;
    }
    if (qjsi_internal_set_import_meta(context, compiled, true, false) < 0) {
        JS_FreeValue(context, compiled);
        return NULL;
    }
    JSModuleDef *module = JS_VALUE_GET_PTR(compiled);
    JS_FreeValue(context, compiled);
    return module;
}

static qjsi_status_t qjsi_register_classes(qjsi_runtime_t *runtime) {
    JS_NewClassID(runtime->js_runtime, &runtime->host_function_class);
    if (JS_NewClass(
            runtime->js_runtime,
            runtime->host_function_class,
            &qjsi_host_function_class_definition) < 0) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }

    JS_NewClassID(runtime->js_runtime, &runtime->host_object_class);
    if (JS_NewClass(
            runtime->js_runtime,
            runtime->host_object_class,
            &qjsi_host_object_class_definition) < 0) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    return QJSI_OK;
}

static int qjsi_interrupt_handler(JSRuntime *js_runtime, void *opaque) {
    (void)js_runtime;
    qjsi_runtime_t *runtime = opaque;
    return atomic_load_explicit(&runtime->stopping, memory_order_acquire) ? 1 : 0;
}

int64_t qjsi_monotonic_milliseconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static struct timespec qjsi_wait_deadline(int64_t monotonic_deadline) {
    struct timespec realtime;
    clock_gettime(CLOCK_REALTIME, &realtime);
    int64_t remaining = monotonic_deadline - qjsi_monotonic_milliseconds();
    if (remaining < 0) {
        remaining = 0;
    }
    realtime.tv_sec += remaining / 1000;
    realtime.tv_nsec += (remaining % 1000) * 1000000;
    if (realtime.tv_nsec >= 1000000000) {
        realtime.tv_sec += 1;
        realtime.tv_nsec -= 1000000000;
    }
    return realtime;
}

static qjsi_status_t qjsi_runtime_initialize(qjsi_runtime_t *runtime) {
    runtime->js_runtime = JS_NewRuntime();
    if (runtime->js_runtime == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    if (runtime->config.memory_limit_bytes > 0) {
        JS_SetMemoryLimit(runtime->js_runtime, runtime->config.memory_limit_bytes);
    }
    if (runtime->config.max_stack_bytes > 0) {
        JS_SetMaxStackSize(runtime->js_runtime, runtime->config.max_stack_bytes);
    }
    JS_SetInterruptHandler(
        runtime->js_runtime, qjsi_interrupt_handler, runtime);
    if (runtime->config.load_module != NULL) {
        JS_SetModuleLoaderFunc2(
            runtime->js_runtime,
            NULL,
            qjsi_module_loader_bridge,
            NULL,
            runtime);
    }
    runtime->context = JS_NewContext(runtime->js_runtime);
    if (runtime->context == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    JS_SetContextOpaque(runtime->context, runtime);
    qjsi_status_t status = qjsi_register_classes(runtime);
    if (status == QJSI_OK) {
        status = qjsi_event_loop_install(runtime);
    }
    if (status == QJSI_OK) {
        status = qjsi_workers_install(runtime);
    }
    if (status == QJSI_OK) {
        status = qjsi_native_modules_install(runtime);
    }
    return status;
}

static bool qjsi_runtime_run_one_turn(qjsi_runtime_t *runtime) {
    pthread_mutex_lock(&runtime->mutex);
    qjsi_task_t *task = runtime->tasks_head;
    if (task != NULL) {
        runtime->tasks_head = task->next;
        if (runtime->tasks_head == NULL) {
            runtime->tasks_tail = NULL;
        }
    }
    pthread_mutex_unlock(&runtime->mutex);

    int64_t deadline = qjsi_event_loop_next_deadline(runtime);
    bool did_work = task != NULL ||
        (deadline >= 0 && deadline <= qjsi_monotonic_milliseconds()) ||
        JS_IsJobPending(runtime->js_runtime);
    runtime->turn_depth++;
    if (task != NULL) {
        task->status = task->function(runtime, task->data);
    }
    qjsi_event_loop_fire_due(runtime);
    qjsi_internal_drain_jobs(runtime);
    runtime->turn_depth--;

    if (task != NULL) {
        pthread_mutex_lock(&runtime->mutex);
        if (task->synchronous) {
            task->done = true;
            pthread_cond_broadcast(&runtime->condition);
            pthread_mutex_unlock(&runtime->mutex);
        } else {
            pthread_mutex_unlock(&runtime->mutex);
            if (task->cancel_data != NULL) {
                task->cancel_data(task->data);
            } else if (task->destroy_data != NULL) {
                task->destroy_data(task->data);
            }
            free(task);
        }
    }
    return did_work;
}

static void qjsi_runtime_cleanup(qjsi_runtime_t *runtime) {
    qjsi_workers_shutdown(runtime);
    pthread_mutex_lock(&runtime->mutex);
    while (runtime->tasks_head != NULL) {
        qjsi_task_t *task = runtime->tasks_head;
        runtime->tasks_head = task->next;
        if (task->synchronous) {
            task->status = QJSI_ERROR_RUNTIME_STOPPED;
            task->done = true;
        } else {
            if (task->destroy_data != NULL) {
                task->destroy_data(task->data);
            }
            free(task);
        }
    }
    pthread_cond_broadcast(&runtime->condition);
    pthread_mutex_unlock(&runtime->mutex);

    if (runtime->context != NULL) {
        qjsi_event_loop_clear(runtime);
        qjsi_native_modules_cleanup(runtime);
        JS_FreeContext(runtime->context);
        runtime->context = NULL;
    }
    if (runtime->js_runtime != NULL) {
        JS_FreeRuntime(runtime->js_runtime);
        runtime->js_runtime = NULL;
    }
    free(runtime->script_or_module_name);
    runtime->script_or_module_name = NULL;
}

static void *qjsi_runtime_thread(void *opaque) {
    qjsi_runtime_t *runtime = opaque;
    runtime->thread = pthread_self();
    runtime->startup_status = qjsi_runtime_initialize(runtime);

    pthread_mutex_lock(&runtime->mutex);
    runtime->ready = true;
    pthread_cond_broadcast(&runtime->condition);
    pthread_mutex_unlock(&runtime->mutex);

    while (runtime->startup_status == QJSI_OK) {
        pthread_mutex_lock(&runtime->mutex);
        while (runtime->tasks_head == NULL &&
               !atomic_load_explicit(&runtime->stopping, memory_order_acquire)) {
            int64_t deadline = qjsi_event_loop_next_deadline(runtime);
            if (deadline < 0) {
                pthread_cond_wait(&runtime->condition, &runtime->mutex);
            } else {
                struct timespec wait_until = qjsi_wait_deadline(deadline);
                if (pthread_cond_timedwait(
                        &runtime->condition, &runtime->mutex, &wait_until) != 0) {
                    break;
                }
            }
        }
        bool stopping = atomic_load_explicit(
            &runtime->stopping, memory_order_acquire);
        pthread_mutex_unlock(&runtime->mutex);
        if (stopping) {
            break;
        }
        qjsi_runtime_run_one_turn(runtime);
    }
    qjsi_runtime_cleanup(runtime);
    return NULL;
}

qjsi_status_t qjsi_internal_dispatch(
    qjsi_runtime_t *runtime,
    qjsi_internal_task_fn function,
    void *data) {
    if (runtime == NULL || function == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    if (qjsi_runtime_is_js_thread(runtime)) {
        runtime->turn_depth++;
        qjsi_status_t status = function(runtime, data);
        runtime->turn_depth--;
        if (runtime->turn_depth == 0) {
            qjsi_event_loop_fire_due(runtime);
            qjsi_internal_drain_jobs(runtime);
        }
        return status;
    }
    if (runtime->config.threading_mode == QJSI_THREADING_CURRENT) {
        return QJSI_ERROR_WRONG_THREAD;
    }

    qjsi_task_t task = {
        .function = function,
        .data = data,
        .synchronous = true,
        .status = QJSI_ERROR_RUNTIME_STOPPED,
    };
    pthread_mutex_lock(&runtime->mutex);
    if (atomic_load_explicit(&runtime->stopping, memory_order_acquire) ||
        runtime->startup_status != QJSI_OK) {
        pthread_mutex_unlock(&runtime->mutex);
        return QJSI_ERROR_RUNTIME_STOPPED;
    }
    if (runtime->tasks_tail == NULL) {
        runtime->tasks_head = &task;
    } else {
        runtime->tasks_tail->next = &task;
    }
    runtime->tasks_tail = &task;
    pthread_cond_signal(&runtime->condition);
    while (!task.done &&
           !atomic_load_explicit(&runtime->stopping, memory_order_acquire)) {
        pthread_cond_wait(&runtime->condition, &runtime->mutex);
    }
    qjsi_status_t status = task.done ? task.status : QJSI_ERROR_RUNTIME_STOPPED;
    pthread_mutex_unlock(&runtime->mutex);
    return status;
}

qjsi_value_t *qjsi_internal_wrap(qjsi_runtime_t *runtime, JSValue value) {
    qjsi_value_t *wrapped = malloc(sizeof(*wrapped));
    if (wrapped == NULL) {
        JS_FreeValue(runtime->context, value);
        return NULL;
    }
    wrapped->runtime = runtime;
    wrapped->value = value;
    atomic_init(&wrapped->references, 1);
    return wrapped;
}

JSValue qjsi_internal_duplicate(qjsi_value_t *value) {
    if (value == NULL || value->runtime == NULL) {
        return JS_UNDEFINED;
    }
    return JS_DupValue(value->runtime->context, value->value);
}

void qjsi_internal_capture_exception(qjsi_runtime_t *runtime) {
    JSValue exception = JS_GetException(runtime->context);
    const char *message = JS_ToCString(runtime->context, exception);
    char *copy = message == NULL ? NULL : strdup(message);
    if (message != NULL) {
        JS_FreeCString(runtime->context, message);
    }
    JS_FreeValue(runtime->context, exception);

    pthread_mutex_lock(&runtime->mutex);
    free(runtime->last_exception);
    runtime->last_exception = copy != NULL ? copy : strdup("JavaScript exception");
    pthread_mutex_unlock(&runtime->mutex);
}

void qjsi_internal_report_exception(qjsi_runtime_t *runtime) {
    qjsi_internal_capture_exception(runtime);
    qjsi_workers_report_exception(runtime, qjsi_last_exception(runtime));
    if (runtime->config.on_unhandled_exception != NULL) {
        runtime->config.on_unhandled_exception(
            runtime, qjsi_last_exception(runtime), runtime->config.user_data);
    }
}

void qjsi_internal_drain_jobs(qjsi_runtime_t *runtime) {
    JSContext *job_context = NULL;
    while (JS_IsJobPending(runtime->js_runtime)) {
        if (JS_ExecutePendingJob(runtime->js_runtime, &job_context) < 0) {
            qjsi_internal_report_exception(runtime);
            break;
        }
    }
}

const char *qjsi_version_string(void) {
    return "0.1.0";
}

const char *qjsi_status_string(qjsi_status_t status) {
    switch (status) {
        case QJSI_OK: return "ok";
        case QJSI_ERROR_INVALID_ARGUMENT: return "invalid argument";
        case QJSI_ERROR_OUT_OF_MEMORY: return "out of memory";
        case QJSI_ERROR_JS_EXCEPTION: return "JavaScript exception";
        case QJSI_ERROR_RUNTIME_STOPPED: return "runtime stopped";
        case QJSI_ERROR_TYPE: return "type error";
        case QJSI_ERROR_WRONG_THREAD: return "operation must run on the owner thread";
    }
    return "unknown status";
}

qjsi_status_t qjsi_runtime_create(
    const qjsi_runtime_config_t *config,
    qjsi_runtime_t **out_runtime) {
    if (out_runtime == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    *out_runtime = NULL;
    qjsi_runtime_t *runtime = calloc(1, sizeof(*runtime));
    if (runtime == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    runtime->next_timer_id = 1;
    runtime->next_worker_id = 1;
    runtime->startup_status = QJSI_OK;
    atomic_init(&runtime->stopping, false);
    if (config != NULL) {
        runtime->config = *config;
    }
    if (runtime->config.max_workers == 0) {
        runtime->config.max_workers = 16;
    }
    if (pthread_mutex_init(&runtime->mutex, NULL) != 0) {
        free(runtime);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    if (pthread_cond_init(&runtime->condition, NULL) != 0) {
        pthread_mutex_destroy(&runtime->mutex);
        free(runtime);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    if (runtime->config.threading_mode == QJSI_THREADING_CURRENT) {
        runtime->thread = pthread_self();
        runtime->startup_status = qjsi_runtime_initialize(runtime);
        runtime->ready = true;
        if (runtime->startup_status != QJSI_OK) {
            qjsi_status_t status = runtime->startup_status;
            qjsi_runtime_cleanup(runtime);
            pthread_cond_destroy(&runtime->condition);
            pthread_mutex_destroy(&runtime->mutex);
            free(runtime->last_exception);
            free(runtime);
            return status;
        }
        *out_runtime = runtime;
        return QJSI_OK;
    }
    if (pthread_create(&runtime->thread, NULL, qjsi_runtime_thread, runtime) != 0) {
        pthread_cond_destroy(&runtime->condition);
        pthread_mutex_destroy(&runtime->mutex);
        free(runtime);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    runtime->thread_started = true;

    pthread_mutex_lock(&runtime->mutex);
    while (!runtime->ready) {
        pthread_cond_wait(&runtime->condition, &runtime->mutex);
    }
    qjsi_status_t status = runtime->startup_status;
    pthread_mutex_unlock(&runtime->mutex);
    if (status != QJSI_OK) {
        qjsi_runtime_destroy(runtime);
        return status;
    }
    *out_runtime = runtime;
    return QJSI_OK;
}

void qjsi_runtime_destroy(qjsi_runtime_t *runtime) {
    if (runtime == NULL) {
        return;
    }
    if (runtime->config.threading_mode == QJSI_THREADING_CURRENT &&
        !qjsi_runtime_is_js_thread(runtime)) {
        return;
    }
    if (runtime->config.threading_mode == QJSI_THREADING_DEDICATED &&
        qjsi_runtime_is_js_thread(runtime)) {
        qjsi_internal_request_stop(runtime);
        return;
    }
    qjsi_internal_request_stop(runtime);
    if (runtime->thread_started) {
        pthread_join(runtime->thread, NULL);
    } else {
        qjsi_runtime_cleanup(runtime);
    }
    pthread_cond_destroy(&runtime->condition);
    pthread_mutex_destroy(&runtime->mutex);
    free(runtime->last_exception);
    free(runtime);
}

void qjsi_internal_request_stop(qjsi_runtime_t *runtime) {
    if (runtime == NULL) {
        return;
    }
    pthread_mutex_lock(&runtime->mutex);
    atomic_store_explicit(&runtime->stopping, true, memory_order_release);
    pthread_cond_broadcast(&runtime->condition);
    pthread_mutex_unlock(&runtime->mutex);
}

bool qjsi_runtime_is_js_thread(qjsi_runtime_t *runtime) {
    /* Match the runtime thread even during initialize (ready is still false)
     * so install-time registration and host APIs can dispatch inline. */
    return runtime != NULL &&
        pthread_equal(pthread_self(), runtime->thread) != 0;
}

void qjsi_internal_notify_wake(qjsi_runtime_t *runtime, int64_t delay_ms) {
    if (runtime == NULL) {
        return;
    }
    pthread_mutex_lock(&runtime->mutex);
    pthread_cond_signal(&runtime->condition);
    pthread_mutex_unlock(&runtime->mutex);
    if (runtime->config.threading_mode != QJSI_THREADING_DEDICATED &&
        runtime->config.on_wake != NULL &&
        !atomic_load_explicit(&runtime->stopping, memory_order_acquire)) {
        runtime->config.on_wake(runtime, delay_ms, runtime->config.user_data);
    }
}

qjsi_status_t qjsi_runtime_pump(qjsi_runtime_t *runtime) {
    if (runtime == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    if (!qjsi_runtime_is_js_thread(runtime)) {
        return QJSI_ERROR_WRONG_THREAD;
    }
    if (atomic_load_explicit(&runtime->stopping, memory_order_acquire)) {
        return QJSI_ERROR_RUNTIME_STOPPED;
    }
    qjsi_runtime_run_one_turn(runtime);
    pthread_mutex_lock(&runtime->mutex);
    bool has_tasks = runtime->tasks_head != NULL;
    pthread_mutex_unlock(&runtime->mutex);
    int64_t deadline = qjsi_event_loop_next_deadline(runtime);
    if (has_tasks) {
        qjsi_internal_notify_wake(runtime, 0);
    } else if (deadline >= 0) {
        int64_t delay = deadline - qjsi_monotonic_milliseconds();
        qjsi_internal_notify_wake(runtime, delay > 0 ? delay : 0);
    }
    return QJSI_OK;
}

int64_t qjsi_runtime_next_deadline(qjsi_runtime_t *runtime) {
    if (runtime == NULL || !qjsi_runtime_is_js_thread(runtime)) {
        return -1;
    }
    return qjsi_event_loop_next_deadline(runtime);
}

bool qjsi_runtime_has_pending_work(qjsi_runtime_t *runtime) {
    if (runtime == NULL || !qjsi_runtime_is_js_thread(runtime)) {
        return false;
    }
    if (runtime->worker_count > 0) {
        return true;
    }
    if (JS_IsJobPending(runtime->js_runtime)) {
        return true;
    }
    if (qjsi_event_loop_next_deadline(runtime) >= 0) {
        return true;
    }
    pthread_mutex_lock(&runtime->mutex);
    bool has_tasks = runtime->tasks_head != NULL;
    pthread_mutex_unlock(&runtime->mutex);
    return has_tasks;
}

typedef struct qjsi_public_task {
    qjsi_task_fn function;
    void *user_data;
} qjsi_public_task_t;

static qjsi_status_t qjsi_run_public_task(qjsi_runtime_t *runtime, void *data) {
    qjsi_public_task_t *task = data;
    task->function(runtime, task->user_data);
    return QJSI_OK;
}

qjsi_status_t qjsi_runtime_post(
    qjsi_runtime_t *runtime,
    qjsi_task_fn function,
    void *user_data) {
    if (runtime == NULL || function == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_public_task_t *public_task = malloc(sizeof(*public_task));
    if (public_task == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    public_task->function = function;
    public_task->user_data = user_data;
    qjsi_status_t status = qjsi_internal_post(
        runtime, qjsi_run_public_task, public_task, free, NULL);
    if (status != QJSI_OK) {
        free(public_task);
    }
    return status;
}

qjsi_status_t qjsi_internal_post(
    qjsi_runtime_t *runtime,
    qjsi_internal_task_fn function,
    void *data,
    void (*destroy_data)(void *data),
    void (*cancel_data)(void *data)) {
    if (runtime == NULL || function == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_task_t *task = calloc(1, sizeof(*task));
    if (task == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    task->function = function;
    task->data = data;
    task->destroy_data = destroy_data;
    task->cancel_data = cancel_data;

    pthread_mutex_lock(&runtime->mutex);
    if (atomic_load_explicit(&runtime->stopping, memory_order_acquire)) {
        pthread_mutex_unlock(&runtime->mutex);
        free(task);
        return QJSI_ERROR_RUNTIME_STOPPED;
    }
    if (runtime->tasks_tail == NULL) {
        runtime->tasks_head = task;
    } else {
        runtime->tasks_tail->next = task;
    }
    runtime->tasks_tail = task;
    pthread_mutex_unlock(&runtime->mutex);
    qjsi_internal_notify_wake(runtime, 0);
    return QJSI_OK;
}

typedef struct qjsi_eval_data {
    const char *source;
    const char *filename;
    qjsi_value_t **result;
    bool as_module;
    bool is_main;
} qjsi_eval_data_t;

static qjsi_status_t qjsi_eval_task(qjsi_runtime_t *runtime, void *opaque) {
    qjsi_eval_data_t *data = opaque;
    qjsi_internal_set_script_name(runtime, data->filename);
    JSValue value;
    if (data->as_module) {
        value = JS_Eval(
            runtime->context,
            data->source,
            strlen(data->source),
            data->filename,
            JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(value)) {
            qjsi_internal_capture_exception(runtime);
            return QJSI_ERROR_JS_EXCEPTION;
        }
        if (qjsi_internal_set_import_meta(
                runtime->context, value, true, data->is_main) < 0) {
            JS_FreeValue(runtime->context, value);
            qjsi_internal_capture_exception(runtime);
            return QJSI_ERROR_JS_EXCEPTION;
        }
        value = JS_EvalFunction(runtime->context, value);
        if (JS_IsException(value)) {
            qjsi_internal_capture_exception(runtime);
            return QJSI_ERROR_JS_EXCEPTION;
        }
        value = qjsi_internal_await(runtime, value);
        if (JS_IsException(value)) {
            qjsi_internal_capture_exception(runtime);
            return QJSI_ERROR_JS_EXCEPTION;
        }
    } else {
        value = JS_Eval(
            runtime->context,
            data->source,
            strlen(data->source),
            data->filename,
            JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(value)) {
            qjsi_internal_capture_exception(runtime);
            return QJSI_ERROR_JS_EXCEPTION;
        }
    }
    if (data->result != NULL) {
        *data->result = qjsi_internal_wrap(runtime, value);
        return *data->result == NULL ? QJSI_ERROR_OUT_OF_MEMORY : QJSI_OK;
    }
    JS_FreeValue(runtime->context, value);
    return QJSI_OK;
}

qjsi_status_t qjsi_eval(
    qjsi_runtime_t *runtime,
    const char *source,
    const char *filename,
    qjsi_value_t **out_value) {
    if (runtime == NULL || source == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    if (out_value != NULL) {
        *out_value = NULL;
    }
    qjsi_eval_data_t data = {
        .source = source,
        .filename = filename == NULL ? "<eval>" : filename,
        .result = out_value,
        .as_module = false,
        .is_main = false,
    };
    return qjsi_internal_dispatch(runtime, qjsi_eval_task, &data);
}

qjsi_status_t qjsi_eval_module(
    qjsi_runtime_t *runtime,
    const char *source,
    const char *filename,
    bool is_main,
    qjsi_value_t **out_value) {
    if (runtime == NULL || source == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    if (out_value != NULL) {
        *out_value = NULL;
    }
    qjsi_eval_data_t data = {
        .source = source,
        .filename = filename == NULL ? "<module>" : filename,
        .result = out_value,
        .as_module = true,
        .is_main = is_main,
    };
    return qjsi_internal_dispatch(runtime, qjsi_eval_task, &data);
}

qjsi_value_t *qjsi_value_retain(qjsi_value_t *value) {
    if (value != NULL) {
        atomic_fetch_add_explicit(&value->references, 1, memory_order_relaxed);
    }
    return value;
}

static qjsi_status_t qjsi_release_value_task(qjsi_runtime_t *runtime, void *data) {
    qjsi_value_t *value = data;
    JS_FreeValue(runtime->context, value->value);
    return QJSI_OK;
}

static void qjsi_release_value_cancel(void *data) {
    qjsi_value_t *value = data;
    if (value->runtime->context != NULL) {
        JS_FreeValue(value->runtime->context, value->value);
    }
    free(value);
}

void qjsi_value_release(qjsi_value_t *value) {
    if (value == NULL ||
        atomic_fetch_sub_explicit(&value->references, 1, memory_order_acq_rel) != 1) {
        return;
    }
    if (qjsi_runtime_is_js_thread(value->runtime)) {
        JS_FreeValue(value->runtime->context, value->value);
        free(value);
        return;
    }
    if (value->runtime->config.threading_mode == QJSI_THREADING_DEDICATED) {
        qjsi_internal_dispatch(
            value->runtime, qjsi_release_value_task, value);
        free(value);
        return;
    }
    if (qjsi_internal_post(
            value->runtime,
            qjsi_release_value_task,
            value,
            free,
            qjsi_release_value_cancel) != QJSI_OK) {
        free(value);
    }
}

qjsi_runtime_t *qjsi_value_runtime(qjsi_value_t *value) {
    return value == NULL ? NULL : value->runtime;
}

typedef struct qjsi_type_data {
    qjsi_value_t *value;
    qjsi_value_type_t result;
} qjsi_type_data_t;

static qjsi_status_t qjsi_type_task(qjsi_runtime_t *runtime, void *opaque) {
    (void)runtime;
    qjsi_type_data_t *data = opaque;
    JSValue value = data->value->value;
    if (JS_IsUndefined(value)) data->result = QJSI_TYPE_UNDEFINED;
    else if (JS_IsNull(value)) data->result = QJSI_TYPE_NULL;
    else if (JS_IsBool(value)) data->result = QJSI_TYPE_BOOL;
    else if (JS_IsNumber(value)) data->result = QJSI_TYPE_NUMBER;
    else if (JS_IsString(value)) data->result = QJSI_TYPE_STRING;
    else if (JS_IsFunction(data->value->runtime->context, value)) {
        data->result = QJSI_TYPE_FUNCTION;
    } else data->result = QJSI_TYPE_OBJECT;
    return QJSI_OK;
}

qjsi_value_type_t qjsi_value_type(qjsi_value_t *value) {
    if (value == NULL) {
        return QJSI_TYPE_UNDEFINED;
    }
    qjsi_type_data_t data = {.value = value, .result = QJSI_TYPE_UNDEFINED};
    qjsi_internal_dispatch(value->runtime, qjsi_type_task, &data);
    return data.result;
}

typedef enum qjsi_new_kind {
    QJSI_NEW_UNDEFINED,
    QJSI_NEW_NULL,
    QJSI_NEW_BOOL,
    QJSI_NEW_NUMBER,
    QJSI_NEW_STRING,
    QJSI_NEW_OBJECT,
} qjsi_new_kind_t;

typedef struct qjsi_new_data {
    qjsi_new_kind_t kind;
    bool boolean;
    double number;
    const char *string;
    qjsi_value_t **result;
} qjsi_new_data_t;

static qjsi_status_t qjsi_new_task(qjsi_runtime_t *runtime, void *opaque) {
    qjsi_new_data_t *data = opaque;
    JSValue value = JS_UNDEFINED;
    switch (data->kind) {
        case QJSI_NEW_UNDEFINED: value = JS_UNDEFINED; break;
        case QJSI_NEW_NULL: value = JS_NULL; break;
        case QJSI_NEW_BOOL: value = JS_NewBool(runtime->context, data->boolean); break;
        case QJSI_NEW_NUMBER: value = JS_NewFloat64(runtime->context, data->number); break;
        case QJSI_NEW_STRING:
            value = JS_NewString(runtime->context, data->string);
            break;
        case QJSI_NEW_OBJECT: value = JS_NewObject(runtime->context); break;
    }
    if (JS_IsException(value)) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    *data->result = qjsi_internal_wrap(runtime, value);
    return *data->result == NULL ? QJSI_ERROR_OUT_OF_MEMORY : QJSI_OK;
}

static qjsi_status_t qjsi_new_value(
    qjsi_runtime_t *runtime, qjsi_new_data_t *data, qjsi_value_t **out_value) {
    if (runtime == NULL || data == NULL || out_value == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    *out_value = NULL;
    data->result = out_value;
    return qjsi_internal_dispatch(runtime, qjsi_new_task, data);
}

qjsi_status_t qjsi_new_undefined(qjsi_runtime_t *runtime, qjsi_value_t **out_value) {
    qjsi_new_data_t data = {.kind = QJSI_NEW_UNDEFINED};
    return qjsi_new_value(runtime, &data, out_value);
}

qjsi_status_t qjsi_new_null(qjsi_runtime_t *runtime, qjsi_value_t **out_value) {
    qjsi_new_data_t data = {.kind = QJSI_NEW_NULL};
    return qjsi_new_value(runtime, &data, out_value);
}

qjsi_status_t qjsi_new_bool(
    qjsi_runtime_t *runtime, bool input, qjsi_value_t **out_value) {
    qjsi_new_data_t data = {.kind = QJSI_NEW_BOOL, .boolean = input};
    return qjsi_new_value(runtime, &data, out_value);
}

qjsi_status_t qjsi_new_number(
    qjsi_runtime_t *runtime, double input, qjsi_value_t **out_value) {
    qjsi_new_data_t data = {.kind = QJSI_NEW_NUMBER, .number = input};
    return qjsi_new_value(runtime, &data, out_value);
}

qjsi_status_t qjsi_new_string(
    qjsi_runtime_t *runtime, const char *input, qjsi_value_t **out_value) {
    if (input == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_new_data_t data = {.kind = QJSI_NEW_STRING, .string = input};
    return qjsi_new_value(runtime, &data, out_value);
}

qjsi_status_t qjsi_new_object(qjsi_runtime_t *runtime, qjsi_value_t **out_value) {
    qjsi_new_data_t data = {.kind = QJSI_NEW_OBJECT};
    return qjsi_new_value(runtime, &data, out_value);
}

typedef struct qjsi_convert_data {
    qjsi_value_t *value;
    bool *boolean;
    double *number;
    char **string;
    size_t *length;
} qjsi_convert_data_t;

static qjsi_status_t qjsi_to_bool_task(qjsi_runtime_t *runtime, void *opaque) {
    qjsi_convert_data_t *data = opaque;
    int result = JS_ToBool(runtime->context, data->value->value);
    if (result < 0) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    *data->boolean = result != 0;
    return QJSI_OK;
}

qjsi_status_t qjsi_to_bool(qjsi_value_t *value, bool *out_value) {
    if (value == NULL || out_value == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_convert_data_t data = {.value = value, .boolean = out_value};
    return qjsi_internal_dispatch(value->runtime, qjsi_to_bool_task, &data);
}

static qjsi_status_t qjsi_to_number_task(qjsi_runtime_t *runtime, void *opaque) {
    qjsi_convert_data_t *data = opaque;
    if (JS_ToFloat64(runtime->context, data->number, data->value->value) < 0) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    return QJSI_OK;
}

qjsi_status_t qjsi_to_number(qjsi_value_t *value, double *out_value) {
    if (value == NULL || out_value == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_convert_data_t data = {.value = value, .number = out_value};
    return qjsi_internal_dispatch(value->runtime, qjsi_to_number_task, &data);
}

static qjsi_status_t qjsi_to_string_task(qjsi_runtime_t *runtime, void *opaque) {
    qjsi_convert_data_t *data = opaque;
    size_t length = 0;
    const char *string = JS_ToCStringLen(runtime->context, &length, data->value->value);
    if (string == NULL) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    char *copy = malloc(length + 1);
    if (copy != NULL) {
        memcpy(copy, string, length);
        copy[length] = '\0';
    }
    JS_FreeCString(runtime->context, string);
    if (copy == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    *data->string = copy;
    if (data->length != NULL) {
        *data->length = length;
    }
    return QJSI_OK;
}

qjsi_status_t qjsi_to_string(
    qjsi_value_t *value, char **out_utf8, size_t *out_length) {
    if (value == NULL || out_utf8 == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    *out_utf8 = NULL;
    qjsi_convert_data_t data = {
        .value = value, .string = out_utf8, .length = out_length};
    return qjsi_internal_dispatch(value->runtime, qjsi_to_string_task, &data);
}

void qjsi_string_free(char *string) {
    free(string);
}

typedef struct qjsi_property_data {
    qjsi_value_t *object;
    const char *name;
    qjsi_value_t *value;
    qjsi_value_t **result;
} qjsi_property_data_t;

static qjsi_status_t qjsi_get_global_task(qjsi_runtime_t *runtime, void *opaque) {
    qjsi_property_data_t *data = opaque;
    JSValue global = JS_GetGlobalObject(runtime->context);
    JSValue value = JS_GetPropertyStr(runtime->context, global, data->name);
    JS_FreeValue(runtime->context, global);
    if (JS_IsException(value)) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    *data->result = qjsi_internal_wrap(runtime, value);
    return *data->result == NULL ? QJSI_ERROR_OUT_OF_MEMORY : QJSI_OK;
}

qjsi_status_t qjsi_get_global(
    qjsi_runtime_t *runtime, const char *name, qjsi_value_t **out_value) {
    if (runtime == NULL || name == NULL || out_value == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    *out_value = NULL;
    qjsi_property_data_t data = {.name = name, .result = out_value};
    return qjsi_internal_dispatch(runtime, qjsi_get_global_task, &data);
}

static qjsi_status_t qjsi_set_global_task(qjsi_runtime_t *runtime, void *opaque) {
    qjsi_property_data_t *data = opaque;
    JSValue global = JS_GetGlobalObject(runtime->context);
    int result = JS_SetPropertyStr(
        runtime->context, global, data->name, qjsi_internal_duplicate(data->value));
    JS_FreeValue(runtime->context, global);
    if (result < 0) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    return QJSI_OK;
}

qjsi_status_t qjsi_set_global(
    qjsi_runtime_t *runtime, const char *name, qjsi_value_t *value) {
    if (runtime == NULL || name == NULL || value == NULL ||
        value->runtime != runtime) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_property_data_t data = {.name = name, .value = value};
    return qjsi_internal_dispatch(runtime, qjsi_set_global_task, &data);
}

static qjsi_status_t qjsi_get_property_task(qjsi_runtime_t *runtime, void *opaque) {
    qjsi_property_data_t *data = opaque;
    JSValue value = JS_GetPropertyStr(
        runtime->context, data->object->value, data->name);
    if (JS_IsException(value)) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    *data->result = qjsi_internal_wrap(runtime, value);
    return *data->result == NULL ? QJSI_ERROR_OUT_OF_MEMORY : QJSI_OK;
}

qjsi_status_t qjsi_get_property(
    qjsi_value_t *object, const char *name, qjsi_value_t **out_value) {
    if (object == NULL || name == NULL || out_value == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    *out_value = NULL;
    qjsi_property_data_t data = {
        .object = object, .name = name, .result = out_value};
    return qjsi_internal_dispatch(object->runtime, qjsi_get_property_task, &data);
}

static qjsi_status_t qjsi_set_property_task(qjsi_runtime_t *runtime, void *opaque) {
    qjsi_property_data_t *data = opaque;
    if (JS_SetPropertyStr(
            runtime->context,
            data->object->value,
            data->name,
            qjsi_internal_duplicate(data->value)) < 0) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    return QJSI_OK;
}

qjsi_status_t qjsi_set_property(
    qjsi_value_t *object, const char *name, qjsi_value_t *value) {
    if (object == NULL || name == NULL || value == NULL ||
        object->runtime != value->runtime) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_property_data_t data = {.object = object, .name = name, .value = value};
    return qjsi_internal_dispatch(object->runtime, qjsi_set_property_task, &data);
}

typedef struct qjsi_call_data {
    qjsi_value_t *function;
    qjsi_value_t *this_value;
    size_t argc;
    qjsi_value_t *const *argv;
    qjsi_value_t **result;
} qjsi_call_data_t;

static qjsi_status_t qjsi_call_task(qjsi_runtime_t *runtime, void *opaque) {
    qjsi_call_data_t *data = opaque;
    JSValue *arguments = NULL;
    if (data->argc > 0) {
        arguments = calloc(data->argc, sizeof(*arguments));
        if (arguments == NULL) {
            return QJSI_ERROR_OUT_OF_MEMORY;
        }
        for (size_t index = 0; index < data->argc; index++) {
            arguments[index] = data->argv[index]->value;
        }
    }
    JSValue this_value = data->this_value == NULL
        ? JS_UNDEFINED : data->this_value->value;
    JSValue result = JS_Call(
        runtime->context,
        data->function->value,
        this_value,
        (int)data->argc,
        (JSValueConst *)arguments);
    free(arguments);
    if (JS_IsException(result)) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    if (data->result != NULL) {
        *data->result = qjsi_internal_wrap(runtime, result);
        return *data->result == NULL ? QJSI_ERROR_OUT_OF_MEMORY : QJSI_OK;
    }
    JS_FreeValue(runtime->context, result);
    return QJSI_OK;
}

qjsi_status_t qjsi_call(
    qjsi_value_t *function,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    qjsi_value_t **out_value) {
    if (function == NULL || argc > INT_MAX || (argc > 0 && argv == NULL) ||
        (this_value != NULL && this_value->runtime != function->runtime)) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    for (size_t index = 0; index < argc; index++) {
        if (argv[index] == NULL || argv[index]->runtime != function->runtime) {
            return QJSI_ERROR_INVALID_ARGUMENT;
        }
    }
    if (out_value != NULL) {
        *out_value = NULL;
    }
    qjsi_call_data_t data = {
        .function = function,
        .this_value = this_value,
        .argc = argc,
        .argv = argv,
        .result = out_value,
    };
    return qjsi_internal_dispatch(function->runtime, qjsi_call_task, &data);
}

typedef struct qjsi_new_host_function_data {
    const char *name;
    int32_t length;
    qjsi_host_function_fn callback;
    void *user_data;
    qjsi_host_object_finalize_fn finalize;
    qjsi_value_t **result;
} qjsi_new_host_function_data_t;

static qjsi_status_t qjsi_new_host_function_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_new_host_function_data_t *data = opaque;
    qjsi_host_function_state_t *state = calloc(1, sizeof(*state));
    if (state == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    state->runtime = runtime;
    state->callback = data->callback;
    state->finalize = data->finalize;
    state->user_data = data->user_data;

    JSValue holder = JS_NewObjectClass(runtime->context, runtime->host_function_class);
    if (JS_IsException(holder)) {
        free(state);
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    JS_SetOpaque(holder, state);
    JSValue function = JS_NewCFunctionData(
        runtime->context,
        qjsi_host_function_call,
        data->length,
        0,
        1,
        &holder);
    JS_FreeValue(runtime->context, holder);
    if (JS_IsException(function)) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    if (data->name != NULL) {
        JS_DefinePropertyValueStr(
            runtime->context,
            function,
            "name",
            JS_NewString(runtime->context, data->name),
            JS_PROP_CONFIGURABLE);
    }
    *data->result = qjsi_internal_wrap(runtime, function);
    return *data->result == NULL ? QJSI_ERROR_OUT_OF_MEMORY : QJSI_OK;
}

qjsi_status_t qjsi_new_host_function(
    qjsi_runtime_t *runtime,
    const char *name,
    int32_t length,
    qjsi_host_function_fn callback,
    void *user_data,
    qjsi_host_object_finalize_fn finalize,
    qjsi_value_t **out_value) {
    if (runtime == NULL || callback == NULL || out_value == NULL || length < 0) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    *out_value = NULL;
    qjsi_new_host_function_data_t data = {
        .name = name,
        .length = length,
        .callback = callback,
        .user_data = user_data,
        .finalize = finalize,
        .result = out_value,
    };
    return qjsi_internal_dispatch(runtime, qjsi_new_host_function_task, &data);
}

static JSValue qjsi_host_function_call(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv,
    int magic,
    JSValue *function_data) {
    (void)magic;
    qjsi_runtime_t *runtime = JS_GetContextOpaque(context);
    qjsi_host_function_state_t *state = JS_GetOpaque(
        function_data[0], runtime->host_function_class);
    if (state == NULL) {
        return JS_ThrowInternalError(context, "invalid QJSI host function");
    }

    qjsi_value_t *this_wrapper = qjsi_internal_wrap(
        runtime, JS_DupValue(context, this_value));
    if (this_wrapper == NULL) {
        return JS_ThrowOutOfMemory(context);
    }
    qjsi_value_t **arguments = NULL;
    if (argc > 0) {
        arguments = calloc((size_t)argc, sizeof(*arguments));
        if (arguments == NULL) {
            qjsi_value_release(this_wrapper);
            return JS_ThrowOutOfMemory(context);
        }
        for (int index = 0; index < argc; index++) {
            arguments[index] = qjsi_internal_wrap(
                runtime, JS_DupValue(context, argv[index]));
            if (arguments[index] == NULL) {
                for (int previous = 0; previous < index; previous++) {
                    qjsi_value_release(arguments[previous]);
                }
                free(arguments);
                qjsi_value_release(this_wrapper);
                return JS_ThrowOutOfMemory(context);
            }
        }
    }

    qjsi_value_t *returned = state->callback(
        runtime, this_wrapper, (size_t)argc, arguments, state->user_data);
    JSValue result = JS_UNDEFINED;
    if (returned != NULL && returned->runtime != runtime) {
        result = JS_ThrowTypeError(context, "host function returned a foreign value");
    } else if (returned != NULL) {
        result = qjsi_internal_duplicate(returned);
    }
    qjsi_value_release(returned);
    for (int index = 0; index < argc; index++) {
        qjsi_value_release(arguments[index]);
    }
    free(arguments);
    qjsi_value_release(this_wrapper);
    return result;
}

static void qjsi_host_function_finalizer(JSRuntime *runtime, JSValueConst value) {
    (void)runtime;
    qjsi_host_function_state_t *state = JS_GetOpaque(
        value, JS_GetClassID(value));
    if (state != NULL) {
        if (state->finalize != NULL) {
            state->finalize(state->user_data);
        }
        free(state);
    }
}

typedef struct qjsi_new_host_object_data {
    qjsi_host_object_callbacks_t callbacks;
    void *user_data;
    qjsi_value_t **result;
} qjsi_new_host_object_data_t;

static qjsi_status_t qjsi_new_host_object_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_new_host_object_data_t *data = opaque;
    qjsi_host_object_state_t *state = calloc(1, sizeof(*state));
    if (state == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    state->runtime = runtime;
    state->callbacks = data->callbacks;
    state->user_data = data->user_data;
    JSValue object = JS_NewObjectClass(runtime->context, runtime->host_object_class);
    if (JS_IsException(object)) {
        free(state);
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    JS_SetOpaque(object, state);
    *data->result = qjsi_internal_wrap(runtime, object);
    return *data->result == NULL ? QJSI_ERROR_OUT_OF_MEMORY : QJSI_OK;
}

qjsi_status_t qjsi_new_host_object(
    qjsi_runtime_t *runtime,
    const qjsi_host_object_callbacks_t *callbacks,
    void *user_data,
    qjsi_value_t **out_value) {
    if (runtime == NULL || callbacks == NULL || out_value == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    *out_value = NULL;
    qjsi_new_host_object_data_t data = {
        .callbacks = *callbacks, .user_data = user_data, .result = out_value};
    return qjsi_internal_dispatch(runtime, qjsi_new_host_object_task, &data);
}

static JSValue qjsi_host_object_get(
    JSContext *context,
    JSValueConst object,
    JSAtom atom,
    JSValueConst receiver) {
    (void)receiver;
    qjsi_runtime_t *runtime = JS_GetContextOpaque(context);
    qjsi_host_object_state_t *state = JS_GetOpaque(
        object, runtime->host_object_class);
    if (state == NULL || state->callbacks.get == NULL) {
        return JS_UNDEFINED;
    }
    const char *property = JS_AtomToCString(context, atom);
    if (property == NULL) {
        return JS_UNDEFINED;
    }
    qjsi_value_t *returned = state->callbacks.get(
        runtime, property, state->user_data);
    JS_FreeCString(context, property);
    JSValue result = JS_UNDEFINED;
    if (returned != NULL && returned->runtime != runtime) {
        result = JS_ThrowTypeError(context, "host object returned a foreign value");
    } else if (returned != NULL) {
        result = qjsi_internal_duplicate(returned);
    }
    qjsi_value_release(returned);
    return result;
}

static int qjsi_host_object_set(
    JSContext *context,
    JSValueConst object,
    JSAtom atom,
    JSValueConst value,
    JSValueConst receiver,
    int flags) {
    (void)receiver;
    (void)flags;
    qjsi_runtime_t *runtime = JS_GetContextOpaque(context);
    qjsi_host_object_state_t *state = JS_GetOpaque(
        object, runtime->host_object_class);
    if (state == NULL || state->callbacks.set == NULL) {
        return 0;
    }
    const char *property = JS_AtomToCString(context, atom);
    if (property == NULL) {
        return 0;
    }
    qjsi_value_t *wrapper = qjsi_internal_wrap(
        runtime, JS_DupValue(context, value));
    if (wrapper == NULL) {
        JS_FreeCString(context, property);
        return -1;
    }
    bool result = state->callbacks.set(
        runtime, property, wrapper, state->user_data);
    qjsi_value_release(wrapper);
    JS_FreeCString(context, property);
    return result ? 1 : 0;
}

static void qjsi_host_object_finalizer(JSRuntime *runtime, JSValueConst value) {
    (void)runtime;
    qjsi_host_object_state_t *state = JS_GetOpaque(
        value, JS_GetClassID(value));
    if (state != NULL) {
        if (state->callbacks.finalize != NULL) {
            state->callbacks.finalize(state->user_data);
        }
        free(state);
    }
}

const char *qjsi_last_exception(qjsi_runtime_t *runtime) {
    if (runtime == NULL) {
        return NULL;
    }
    return runtime->last_exception;
}
