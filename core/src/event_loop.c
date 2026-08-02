#include "internal.h"

#include <math.h>
#include <stdlib.h>

struct qjsi_timer {
    uint32_t id;
    int64_t deadline;
    int64_t interval;
    JSValue callback;
    int argc;
    JSValue *argv;
    bool cancelled;
    struct qjsi_timer *next;
};

static void qjsi_timer_free(qjsi_runtime_t *runtime, qjsi_timer_t *timer) {
    JS_FreeValue(runtime->context, timer->callback);
    for (int index = 0; index < timer->argc; index++) {
        JS_FreeValue(runtime->context, timer->argv[index]);
    }
    free(timer->argv);
    free(timer);
}

static void qjsi_timer_insert(qjsi_runtime_t *runtime, qjsi_timer_t *timer) {
    qjsi_timer_t **position = &runtime->timers;
    while (*position != NULL && (*position)->deadline <= timer->deadline) {
        position = &(*position)->next;
    }
    timer->next = *position;
    *position = timer;
    int64_t delay = timer->deadline - qjsi_monotonic_milliseconds();
    qjsi_internal_notify_wake(runtime, delay > 0 ? delay : 0);
}

static JSValue qjsi_set_timer(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv,
    bool repeating) {
    (void)this_value;
    qjsi_runtime_t *runtime = JS_GetContextOpaque(context);
    if (argc < 1 || !JS_IsFunction(context, argv[0])) {
        return JS_ThrowTypeError(context, "timer callback must be a function");
    }
    double delay = 0;
    if (argc >= 2 && JS_ToFloat64(context, &delay, argv[1]) < 0) {
        return JS_EXCEPTION;
    }
    if (!isfinite(delay) || delay < 0) {
        delay = 0;
    }

    qjsi_timer_t *timer = calloc(1, sizeof(*timer));
    if (timer == NULL) {
        return JS_ThrowOutOfMemory(context);
    }
    timer->id = runtime->next_timer_id++;
    if (timer->id == 0) {
        timer->id = runtime->next_timer_id++;
    }
    int64_t milliseconds = delay > (double)INT64_MAX
        ? INT64_MAX : (int64_t)delay;
    timer->interval = repeating ? (milliseconds > 0 ? milliseconds : 1) : 0;
    timer->deadline = qjsi_monotonic_milliseconds() + milliseconds;
    timer->callback = JS_DupValue(context, argv[0]);
    timer->argc = argc > 2 ? argc - 2 : 0;
    if (timer->argc > 0) {
        timer->argv = calloc((size_t)timer->argc, sizeof(*timer->argv));
        if (timer->argv == NULL) {
            qjsi_timer_free(runtime, timer);
            return JS_ThrowOutOfMemory(context);
        }
        for (int index = 0; index < timer->argc; index++) {
            timer->argv[index] = JS_DupValue(context, argv[index + 2]);
        }
    }
    qjsi_timer_insert(runtime, timer);
    return JS_NewUint32(context, timer->id);
}

static JSValue qjsi_set_timeout(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv) {
    return qjsi_set_timer(context, this_value, argc, argv, false);
}

static JSValue qjsi_set_interval(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv) {
    return qjsi_set_timer(context, this_value, argc, argv, true);
}

static JSValue qjsi_clear_timer(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv) {
    (void)this_value;
    qjsi_runtime_t *runtime = JS_GetContextOpaque(context);
    uint32_t id = 0;
    if (argc < 1 || JS_ToUint32(context, &id, argv[0]) < 0) {
        return JS_UNDEFINED;
    }
    qjsi_timer_t **position = &runtime->timers;
    if (runtime->active_timer != NULL && runtime->active_timer->id == id) {
        runtime->active_timer->cancelled = true;
        return JS_UNDEFINED;
    }
    while (*position != NULL) {
        if ((*position)->id == id) {
            qjsi_timer_t *timer = *position;
            *position = timer->next;
            qjsi_timer_free(runtime, timer);
            break;
        }
        position = &(*position)->next;
    }
    int64_t deadline = qjsi_event_loop_next_deadline(runtime);
    if (deadline >= 0) {
        int64_t delay = deadline - qjsi_monotonic_milliseconds();
        qjsi_internal_notify_wake(runtime, delay > 0 ? delay : 0);
    }
    return JS_UNDEFINED;
}

static JSValue qjsi_microtask_job(
    JSContext *context, int argc, JSValueConst *argv) {
    if (argc != 1) {
        return JS_UNDEFINED;
    }
    return JS_Call(context, argv[0], JS_UNDEFINED, 0, NULL);
}

static JSValue qjsi_queue_microtask(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv) {
    (void)this_value;
    if (argc < 1 || !JS_IsFunction(context, argv[0])) {
        return JS_ThrowTypeError(context, "microtask callback must be a function");
    }
    if (JS_EnqueueJob(context, qjsi_microtask_job, 1, &argv[0]) < 0) {
        return JS_EXCEPTION;
    }
    return JS_UNDEFINED;
}

static int qjsi_install_function(
    qjsi_runtime_t *runtime,
    JSValue global,
    const char *name,
    JSCFunction *function,
    int length) {
    JSValue value = JS_NewCFunction(runtime->context, function, name, length);
    if (JS_IsException(value)) {
        return -1;
    }
    return JS_SetPropertyStr(runtime->context, global, name, value);
}

qjsi_status_t qjsi_event_loop_install(qjsi_runtime_t *runtime) {
    JSValue global = JS_GetGlobalObject(runtime->context);
    int result = 0;
    result |= qjsi_install_function(
        runtime, global, "setTimeout", qjsi_set_timeout, 2);
    result |= qjsi_install_function(
        runtime, global, "clearTimeout", qjsi_clear_timer, 1);
    result |= qjsi_install_function(
        runtime, global, "setInterval", qjsi_set_interval, 2);
    result |= qjsi_install_function(
        runtime, global, "clearInterval", qjsi_clear_timer, 1);
    result |= qjsi_install_function(
        runtime, global, "queueMicrotask", qjsi_queue_microtask, 1);
    JS_FreeValue(runtime->context, global);
    if (result < 0) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    return QJSI_OK;
}

void qjsi_event_loop_clear(qjsi_runtime_t *runtime) {
    while (runtime->timers != NULL) {
        qjsi_timer_t *timer = runtime->timers;
        runtime->timers = timer->next;
        qjsi_timer_free(runtime, timer);
    }
}

int64_t qjsi_event_loop_next_deadline(qjsi_runtime_t *runtime) {
    return runtime->timers == NULL ? -1 : runtime->timers->deadline;
}

void qjsi_event_loop_fire_due(qjsi_runtime_t *runtime) {
    int64_t now = qjsi_monotonic_milliseconds();
    while (runtime->timers != NULL && runtime->timers->deadline <= now) {
        qjsi_timer_t *timer = runtime->timers;
        runtime->timers = timer->next;
        timer->next = NULL;

        bool repeating = timer->interval > 0;
        runtime->active_timer = timer;
        JSValue result = JS_Call(
            runtime->context,
            timer->callback,
            JS_UNDEFINED,
            timer->argc,
            (JSValueConst *)timer->argv);
        if (JS_IsException(result)) {
            qjsi_internal_report_exception(runtime);
        } else {
            JS_FreeValue(runtime->context, result);
        }
        runtime->active_timer = NULL;
        if (repeating && !timer->cancelled) {
            timer->deadline = now + timer->interval;
            qjsi_timer_insert(runtime, timer);
        } else {
            qjsi_timer_free(runtime, timer);
        }
        now = qjsi_monotonic_milliseconds();
    }
}
