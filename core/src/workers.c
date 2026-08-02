#include "internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef enum qjsi_worker_delivery_kind {
    QJSI_WORKER_DELIVER_MESSAGE,
    QJSI_WORKER_DELIVER_ERROR,
} qjsi_worker_delivery_kind_t;

typedef struct qjsi_worker_delivery {
    qjsi_worker_t *worker;
    qjsi_worker_delivery_kind_t kind;
    bool to_parent;
    char *payload;
    size_t length;
} qjsi_worker_delivery_t;

typedef struct qjsi_clone_stack {
    JSValueConst *values;
    size_t count;
    size_t capacity;
} qjsi_clone_stack_t;

struct qjsi_worker {
    qjsi_runtime_t *parent;
    qjsi_runtime_t *child;
    JSValue parent_object;
    uint32_t id;
    atomic_bool terminated;
    struct qjsi_worker *next;
};

static JSValue qjsi_worker_constructor(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv);
static JSValue qjsi_worker_post_message(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv);
static JSValue qjsi_worker_terminate_js(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv);
static JSValue qjsi_worker_scope_post_message(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv);
static JSValue qjsi_worker_scope_close(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv);
static void qjsi_worker_finalizer(
    JSRuntime *runtime, JSValueConst value);

static const JSClassDef qjsi_worker_class_definition = {
    .class_name = "Worker",
    .finalizer = qjsi_worker_finalizer,
};

static bool qjsi_clone_stack_contains(
    JSContext *context, qjsi_clone_stack_t *stack, JSValueConst value) {
    for (size_t index = 0; index < stack->count; index++) {
        if (JS_IsStrictEqual(context, stack->values[index], value)) {
            return true;
        }
    }
    return false;
}

static int qjsi_clone_stack_push(
    JSContext *context, qjsi_clone_stack_t *stack, JSValueConst value) {
    if (qjsi_clone_stack_contains(context, stack, value)) {
        JS_ThrowTypeError(context, "postMessage value contains a cycle");
        return -1;
    }
    if (stack->count == stack->capacity) {
        size_t capacity = stack->capacity == 0 ? 16 : stack->capacity * 2;
        JSValueConst *values = realloc(stack->values, capacity * sizeof(*values));
        if (values == NULL) {
            JS_ThrowOutOfMemory(context);
            return -1;
        }
        stack->values = values;
        stack->capacity = capacity;
    }
    stack->values[stack->count++] = value;
    return 0;
}

static bool qjsi_is_plain_object(JSContext *context, JSValueConst value) {
    JSValue prototype = JS_GetPrototype(context, value);
    if (JS_IsException(prototype)) {
        return false;
    }
    if (JS_IsNull(prototype)) {
        JS_FreeValue(context, prototype);
        return true;
    }
    JSValue global = JS_GetGlobalObject(context);
    JSValue constructor = JS_GetPropertyStr(context, global, "Object");
    JSValue object_prototype = JS_GetPropertyStr(context, constructor, "prototype");
    bool result = !JS_IsException(object_prototype) &&
        JS_IsStrictEqual(context, prototype, object_prototype);
    JS_FreeValue(context, object_prototype);
    JS_FreeValue(context, constructor);
    JS_FreeValue(context, global);
    JS_FreeValue(context, prototype);
    return result;
}

static int qjsi_validate_clone(
    JSContext *context, JSValueConst value, qjsi_clone_stack_t *stack) {
    if (JS_IsNull(value) || JS_IsBool(value) || JS_IsString(value)) {
        return 0;
    }
    if (JS_IsNumber(value)) {
        double number = 0;
        if (JS_ToFloat64(context, &number, value) < 0) {
            return -1;
        }
        if (!isfinite(number)) {
            JS_ThrowTypeError(context, "postMessage only supports finite numbers");
            return -1;
        }
        return 0;
    }
    if (JS_IsUndefined(value) || JS_IsSymbol(value) || JS_IsBigInt(value) ||
        JS_IsFunction(context, value)) {
        JS_ThrowTypeError(context, "postMessage value is not cloneable");
        return -1;
    }
    if (!JS_IsObject(value) ||
        (!JS_IsArray(value) && !qjsi_is_plain_object(context, value))) {
        JS_ThrowTypeError(
            context, "postMessage only supports arrays and plain objects");
        return -1;
    }
    if (qjsi_clone_stack_push(context, stack, value) < 0) {
        return -1;
    }

    JSPropertyEnum *properties = NULL;
    uint32_t property_count = 0;
    if (JS_GetOwnPropertyNames(
            context,
            &properties,
            &property_count,
            value,
            JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        stack->count--;
        return -1;
    }
    int result = 0;
    for (uint32_t index = 0; index < property_count; index++) {
        JSValue property = JS_GetProperty(context, value, properties[index].atom);
        if (JS_IsException(property) ||
            qjsi_validate_clone(context, property, stack) < 0) {
            JS_FreeValue(context, property);
            result = -1;
            break;
        }
        JS_FreeValue(context, property);
    }
    JS_FreePropertyEnum(context, properties, property_count);
    stack->count--;
    return result;
}

static int qjsi_serialize(
    JSContext *context,
    JSValueConst value,
    char **out_payload,
    size_t *out_length) {
    qjsi_clone_stack_t stack = {0};
    if (qjsi_validate_clone(context, value, &stack) < 0) {
        free(stack.values);
        return -1;
    }
    free(stack.values);

    JSValue json = JS_JSONStringify(context, value, JS_UNDEFINED, JS_UNDEFINED);
    if (JS_IsException(json)) {
        return -1;
    }
    size_t length = 0;
    const char *characters = JS_ToCStringLen(context, &length, json);
    if (characters == NULL) {
        JS_FreeValue(context, json);
        return -1;
    }
    char *copy = malloc(length + 1);
    if (copy == NULL) {
        JS_FreeCString(context, characters);
        JS_FreeValue(context, json);
        JS_ThrowOutOfMemory(context);
        return -1;
    }
    memcpy(copy, characters, length);
    copy[length] = '\0';
    JS_FreeCString(context, characters);
    JS_FreeValue(context, json);
    *out_payload = copy;
    *out_length = length;
    return 0;
}

static void qjsi_worker_delivery_free(void *opaque) {
    qjsi_worker_delivery_t *delivery = opaque;
    if (delivery != NULL) {
        free(delivery->payload);
        free(delivery);
    }
}

static qjsi_status_t qjsi_worker_deliver(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_worker_delivery_t *delivery = opaque;
    qjsi_worker_t *worker = delivery->worker;
    if (atomic_load_explicit(&worker->terminated, memory_order_acquire)) {
        return QJSI_OK;
    }

    JSValue target = JS_UNDEFINED;
    if (delivery->to_parent) {
        target = JS_DupValue(runtime->context, worker->parent_object);
    } else {
        target = JS_GetGlobalObject(runtime->context);
    }
    const char *handler_name = delivery->kind == QJSI_WORKER_DELIVER_ERROR
        ? "onerror" : "onmessage";
    JSValue handler = JS_GetPropertyStr(runtime->context, target, handler_name);
    if (JS_IsException(handler)) {
        JS_FreeValue(runtime->context, target);
        qjsi_internal_report_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    if (!JS_IsFunction(runtime->context, handler)) {
        JS_FreeValue(runtime->context, handler);
        JS_FreeValue(runtime->context, target);
        return QJSI_OK;
    }

    JSValue event = JS_NewObject(runtime->context);
    JSValue data;
    if (delivery->kind == QJSI_WORKER_DELIVER_ERROR) {
        data = JS_NewStringLen(
            runtime->context, delivery->payload, delivery->length);
        JS_SetPropertyStr(
            runtime->context,
            event,
            "message",
            JS_DupValue(runtime->context, data));
    } else {
        data = JS_ParseJSON(
            runtime->context,
            delivery->payload,
            delivery->length,
            "<worker-message>");
    }
    if (JS_IsException(data)) {
        JS_FreeValue(runtime->context, event);
        JS_FreeValue(runtime->context, handler);
        JS_FreeValue(runtime->context, target);
        qjsi_internal_report_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    JS_SetPropertyStr(runtime->context, event, "data", data);
    JSValue result = JS_Call(runtime->context, handler, target, 1, &event);
    JS_FreeValue(runtime->context, event);
    JS_FreeValue(runtime->context, handler);
    JS_FreeValue(runtime->context, target);
    if (JS_IsException(result)) {
        qjsi_internal_report_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    JS_FreeValue(runtime->context, result);
    return QJSI_OK;
}

static int qjsi_worker_queue_delivery(
    qjsi_worker_t *worker,
    bool to_parent,
    qjsi_worker_delivery_kind_t kind,
    char *payload,
    size_t length) {
    if (worker == NULL ||
        atomic_load_explicit(&worker->terminated, memory_order_acquire)) {
        free(payload);
        return -1;
    }
    qjsi_runtime_t *receiver = to_parent ? worker->parent : worker->child;
    if (receiver == NULL) {
        free(payload);
        return -1;
    }
    qjsi_worker_delivery_t *delivery = calloc(1, sizeof(*delivery));
    if (delivery == NULL) {
        free(payload);
        return -1;
    }
    delivery->worker = worker;
    delivery->kind = kind;
    delivery->to_parent = to_parent;
    delivery->payload = payload;
    delivery->length = length;
    qjsi_status_t status = qjsi_internal_post(
        receiver,
        qjsi_worker_deliver,
        delivery,
        qjsi_worker_delivery_free,
        NULL);
    if (status != QJSI_OK) {
        qjsi_worker_delivery_free(delivery);
        return -1;
    }
    return 0;
}

static JSValue qjsi_worker_send(
    JSContext *context,
    qjsi_worker_t *worker,
    bool to_parent,
    int argc,
    JSValueConst *argv) {
    if (worker == NULL ||
        atomic_load_explicit(&worker->terminated, memory_order_acquire)) {
        return JS_ThrowTypeError(context, "Worker is terminated");
    }
    if (argc < 1) {
        return JS_ThrowTypeError(context, "postMessage requires a value");
    }
    char *payload = NULL;
    size_t length = 0;
    if (qjsi_serialize(context, argv[0], &payload, &length) < 0) {
        return JS_EXCEPTION;
    }
    if (qjsi_worker_queue_delivery(
            worker, to_parent, QJSI_WORKER_DELIVER_MESSAGE, payload, length) < 0) {
        return JS_ThrowInternalError(context, "could not deliver Worker message");
    }
    return JS_UNDEFINED;
}

static qjsi_status_t qjsi_worker_install_scope_task(
    qjsi_runtime_t *runtime, void *data) {
    (void)data;
    return qjsi_workers_install(runtime);
}

typedef struct qjsi_worker_startup {
    qjsi_worker_t *worker;
    char *source;
} qjsi_worker_startup_t;

static void qjsi_worker_startup_free(void *opaque) {
    qjsi_worker_startup_t *startup = opaque;
    if (startup != NULL) {
        free(startup->source);
        free(startup);
    }
}

static qjsi_status_t qjsi_worker_start(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_worker_startup_t *startup = opaque;
    qjsi_status_t status = qjsi_eval(
        runtime, startup->source, "<worker>", NULL);
    if (status != QJSI_OK &&
        !atomic_load_explicit(
            &startup->worker->terminated, memory_order_acquire)) {
        const char *message = qjsi_last_exception(runtime);
        if (message == NULL) {
            message = qjsi_status_string(status);
        }
        char *copy = strdup(message);
        if (copy != NULL) {
            qjsi_worker_queue_delivery(
                startup->worker,
                true,
                QJSI_WORKER_DELIVER_ERROR,
                copy,
                strlen(copy));
        }
    }
    return status;
}

static void qjsi_worker_terminate(qjsi_worker_t *worker) {
    if (worker == NULL ||
        atomic_exchange_explicit(
            &worker->terminated, true, memory_order_acq_rel)) {
        return;
    }
    if (worker->parent != NULL && worker->parent->worker_count > 0) {
        worker->parent->worker_count--;
    }
    if (worker->child != NULL) {
        qjsi_runtime_destroy(worker->child);
        worker->child = NULL;
    }
    if (worker->parent != NULL &&
        worker->parent->context != NULL &&
        !JS_IsUndefined(worker->parent_object)) {
        JS_FreeValue(worker->parent->context, worker->parent_object);
        worker->parent_object = JS_UNDEFINED;
    }
}

static JSValue qjsi_worker_constructor(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv) {
    (void)this_value;
    qjsi_runtime_t *parent = JS_GetContextOpaque(context);
    if (argc < 1) {
        return JS_ThrowTypeError(context, "Worker requires a script name");
    }
    if (parent->config.resolve_worker_script == NULL) {
        return JS_ThrowTypeError(context, "no Worker script resolver is configured");
    }
    if (parent->worker_count >= parent->config.max_workers) {
        return JS_ThrowRangeError(context, "Worker limit reached");
    }
    const char *specifier = JS_ToCString(context, argv[0]);
    if (specifier == NULL) {
        return JS_EXCEPTION;
    }
    char *source = NULL;
    size_t source_length = 0;
    qjsi_status_t status = parent->config.resolve_worker_script(
        parent,
        specifier,
        &source,
        &source_length,
        parent->config.user_data);
    JS_FreeCString(context, specifier);
    if (status != QJSI_OK || source == NULL) {
        free(source);
        return JS_ThrowReferenceError(context, "Worker script could not be resolved");
    }
    if (source_length == 0) {
        source_length = strlen(source);
    }
    if (source_length == SIZE_MAX) {
        free(source);
        return JS_ThrowRangeError(context, "Worker script is too large");
    }
    char *terminated_source = malloc(source_length + 1);
    if (terminated_source == NULL) {
        free(source);
        return JS_ThrowOutOfMemory(context);
    }
    memcpy(terminated_source, source, source_length);
    terminated_source[source_length] = '\0';
    free(source);

    qjsi_worker_t *worker = calloc(1, sizeof(*worker));
    if (worker == NULL) {
        free(terminated_source);
        return JS_ThrowOutOfMemory(context);
    }
    worker->parent = parent;
    worker->id = parent->next_worker_id++;
    atomic_init(&worker->terminated, false);
    worker->parent_object = JS_NewObjectClass(context, parent->worker_class);
    if (JS_IsException(worker->parent_object)) {
        free(terminated_source);
        free(worker);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(worker->parent_object, worker);
    JS_SetPropertyStr(
        context,
        worker->parent_object,
        "postMessage",
        JS_NewCFunction(context, qjsi_worker_post_message, "postMessage", 1));
    JS_SetPropertyStr(
        context,
        worker->parent_object,
        "terminate",
        JS_NewCFunction(context, qjsi_worker_terminate_js, "terminate", 0));
    JS_SetPropertyStr(context, worker->parent_object, "onmessage", JS_NULL);
    JS_SetPropertyStr(context, worker->parent_object, "onerror", JS_NULL);

    qjsi_runtime_config_t child_config = parent->config;
    child_config.threading_mode = QJSI_THREADING_DEDICATED;
    child_config.on_wake = NULL;
    status = qjsi_runtime_create(&child_config, &worker->child);
    if (status != QJSI_OK) {
        JSValue result = worker->parent_object;
        JS_SetOpaque(result, NULL);
        free(worker);
        free(terminated_source);
        JS_FreeValue(context, result);
        return JS_ThrowInternalError(context, "could not create Worker runtime");
    }
    worker->child->worker_scope = worker;
    status = qjsi_internal_dispatch(
        worker->child, qjsi_worker_install_scope_task, NULL);
    if (status != QJSI_OK) {
        qjsi_runtime_destroy(worker->child);
        JS_SetOpaque(worker->parent_object, NULL);
        JS_FreeValue(context, worker->parent_object);
        free(worker);
        free(terminated_source);
        return JS_ThrowInternalError(context, "could not initialize Worker runtime");
    }

    worker->next = parent->workers;
    parent->workers = worker;
    parent->worker_count++;
    JSValue result = JS_DupValue(context, worker->parent_object);
    qjsi_worker_startup_t *startup = calloc(1, sizeof(*startup));
    if (startup == NULL) {
        free(terminated_source);
        qjsi_worker_terminate(worker);
        JS_FreeValue(context, result);
        return JS_ThrowOutOfMemory(context);
    }
    startup->worker = worker;
    startup->source = terminated_source;
    status = qjsi_internal_post(
        worker->child,
        qjsi_worker_start,
        startup,
        qjsi_worker_startup_free,
        NULL);
    if (status != QJSI_OK) {
        qjsi_worker_startup_free(startup);
        qjsi_worker_terminate(worker);
        JS_FreeValue(context, result);
        return JS_ThrowInternalError(context, "could not start Worker runtime");
    }
    return result;
}

static JSValue qjsi_worker_post_message(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv) {
    qjsi_runtime_t *runtime = JS_GetContextOpaque(context);
    qjsi_worker_t *worker = JS_GetOpaque2(
        context, this_value, runtime->worker_class);
    if (worker == NULL) {
        return JS_EXCEPTION;
    }
    return qjsi_worker_send(context, worker, false, argc, argv);
}

static JSValue qjsi_worker_terminate_js(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv) {
    (void)argc;
    (void)argv;
    qjsi_runtime_t *runtime = JS_GetContextOpaque(context);
    qjsi_worker_t *worker = JS_GetOpaque2(
        context, this_value, runtime->worker_class);
    if (worker == NULL) {
        return JS_EXCEPTION;
    }
    qjsi_worker_terminate(worker);
    return JS_UNDEFINED;
}

static JSValue qjsi_worker_scope_post_message(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv) {
    (void)this_value;
    qjsi_runtime_t *runtime = JS_GetContextOpaque(context);
    return qjsi_worker_send(
        context, runtime->worker_scope, true, argc, argv);
}

static JSValue qjsi_worker_scope_close(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv) {
    (void)this_value;
    (void)argc;
    (void)argv;
    qjsi_runtime_t *runtime = JS_GetContextOpaque(context);
    qjsi_internal_request_stop(runtime);
    return JS_UNDEFINED;
}

static void qjsi_worker_finalizer(
    JSRuntime *runtime, JSValueConst value) {
    (void)runtime;
    qjsi_worker_t *worker = JS_GetOpaque(value, JS_GetClassID(value));
    if (worker == NULL) {
        return;
    }
    qjsi_runtime_t *parent = worker->parent;
    if (parent != NULL) {
        qjsi_worker_t **position = &parent->workers;
        while (*position != NULL) {
            if (*position == worker) {
                *position = worker->next;
                break;
            }
            position = &(*position)->next;
        }
        if (!atomic_exchange_explicit(
                &worker->terminated, true, memory_order_acq_rel) &&
            parent->worker_count > 0) {
            parent->worker_count--;
        }
    }
    if (worker->child != NULL) {
        qjsi_runtime_destroy(worker->child);
    }
    free(worker);
}

qjsi_status_t qjsi_workers_install(qjsi_runtime_t *runtime) {
    if (runtime->worker_class == 0) {
        JS_NewClassID(runtime->js_runtime, &runtime->worker_class);
        if (JS_NewClass(
                runtime->js_runtime,
                runtime->worker_class,
                &qjsi_worker_class_definition) < 0) {
            return QJSI_ERROR_OUT_OF_MEMORY;
        }
    }
    JSValue global = JS_GetGlobalObject(runtime->context);
    JSValue constructor = JS_NewCFunction2(
        runtime->context,
        qjsi_worker_constructor,
        "Worker",
        1,
        JS_CFUNC_constructor,
        0);
    int result = JS_SetPropertyStr(
        runtime->context, global, "Worker", constructor);
    if (runtime->worker_scope != NULL) {
        result |= JS_SetPropertyStr(
            runtime->context,
            global,
            "self",
            JS_DupValue(runtime->context, global));
        result |= JS_SetPropertyStr(
            runtime->context,
            global,
            "postMessage",
            JS_NewCFunction(
                runtime->context,
                qjsi_worker_scope_post_message,
                "postMessage",
                1));
        result |= JS_SetPropertyStr(
            runtime->context,
            global,
            "close",
            JS_NewCFunction(
                runtime->context, qjsi_worker_scope_close, "close", 0));
        result |= JS_SetPropertyStr(runtime->context, global, "onmessage", JS_NULL);
    }
    JS_FreeValue(runtime->context, global);
    if (result < 0) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    return QJSI_OK;
}

void qjsi_workers_report_exception(qjsi_runtime_t *runtime, const char *message) {
    qjsi_worker_t *worker = runtime == NULL ? NULL : runtime->worker_scope;
    if (worker == NULL || message == NULL ||
        atomic_load_explicit(&worker->terminated, memory_order_acquire)) {
        return;
    }
    char *copy = strdup(message);
    if (copy != NULL) {
        qjsi_worker_queue_delivery(
            worker,
            true,
            QJSI_WORKER_DELIVER_ERROR,
            copy,
            strlen(copy));
    }
}

void qjsi_workers_shutdown(qjsi_runtime_t *runtime) {
    qjsi_worker_t *worker = runtime->workers;
    runtime->workers = NULL;
    while (worker != NULL) {
        qjsi_worker_t *next = worker->next;
        atomic_store_explicit(&worker->terminated, true, memory_order_release);
        if (worker->child != NULL) {
            qjsi_runtime_destroy(worker->child);
            worker->child = NULL;
        }
        bool retained_object = runtime->context != NULL &&
            !JS_IsUndefined(worker->parent_object);
        if (retained_object) {
            JS_SetOpaque(worker->parent_object, NULL);
            JS_FreeValue(runtime->context, worker->parent_object);
            free(worker);
        }
        worker = next;
    }
}
