#include "internal.h"

#include <stdlib.h>
#include <string.h>

static const char qjsi_bridge_bootstrap[] =
    "(function (internals) {\n"
    "  var exports = {};\n"
    "  var reserved = {\n"
    "    export: true,\n"
    "    emit: true,\n"
    "    addListener: true,\n"
    "    removeListener: true\n"
    "  };\n"
    "  for (var key in internals) {\n"
    "    if (Object.prototype.hasOwnProperty.call(internals, key) &&\n"
    "        key.indexOf('__') !== 0) {\n"
    "      exports[key] = internals[key];\n"
    "    }\n"
    "  }\n"
    "  exports.addListener = function (event, fn) {\n"
    "    if (typeof event !== 'string' || typeof fn !== 'function') {\n"
    "      throw new TypeError('addListener(event, fn) requires a string and function');\n"
    "    }\n"
    "    internals.__addListener(event, fn);\n"
    "  };\n"
    "  exports.removeListener = function (event, fn) {\n"
    "    if (typeof event !== 'string' || typeof fn !== 'function') {\n"
    "      throw new TypeError('removeListener(event, fn) requires a string and function');\n"
    "    }\n"
    "    internals.__removeListener(event, fn);\n"
    "  };\n"
    "  exports.emit = function (event, payload) {\n"
    "    if (typeof event !== 'string') {\n"
    "      throw new TypeError('emit(event, payload) requires a string event');\n"
    "    }\n"
    "    internals.__emitToNative(event, payload);\n"
    "  };\n"
    "  exports.export = function (name, fn) {\n"
    "    if (typeof name !== 'string' || typeof fn !== 'function') {\n"
    "      throw new TypeError('export(name, fn) requires a string and function');\n"
    "    }\n"
    "    if (Object.prototype.hasOwnProperty.call(reserved, name) ||\n"
    "        name.indexOf('__') === 0) {\n"
    "      throw new TypeError('reserved export name');\n"
    "    }\n"
    "    internals.__exportJs(name, fn);\n"
    "  };\n"
    "  return exports;\n"
    "})(__qjsi_internals);\n";

typedef enum qjsi_bridge_slot_kind {
    QJSI_BRIDGE_SLOT_VALUE = 0,
    QJSI_BRIDGE_SLOT_FUNCTION,
    QJSI_BRIDGE_SLOT_ASYNC
} qjsi_bridge_slot_kind_t;

typedef struct qjsi_bridge_slot {
    char *name;
    qjsi_bridge_slot_kind_t kind;
    qjsi_value_type_t value_type;
    bool bool_value;
    double number_value;
    char *string_value;
    int32_t length;
    qjsi_host_function_fn sync_fn;
    qjsi_native_async_fn async_fn;
    void *user_data;
    qjsi_host_object_finalize_fn finalize;
    struct qjsi_bridge_slot *next;
} qjsi_bridge_slot_t;

typedef struct qjsi_bridge_handler {
    char *event;
    qjsi_native_event_fn callback;
    void *user_data;
    qjsi_host_object_finalize_fn finalize;
    struct qjsi_bridge_handler *next;
} qjsi_bridge_handler_t;

typedef struct qjsi_bridge_js_export {
    char *name;
    qjsi_value_t *function;
    struct qjsi_bridge_js_export *next;
} qjsi_bridge_js_export_t;

typedef struct qjsi_bridge_js_listener {
    char *event;
    qjsi_value_t *function;
    struct qjsi_bridge_js_listener *next;
} qjsi_bridge_js_listener_t;

typedef struct qjsi_bridge_live {
    qjsi_native_module_t *module;
    qjsi_bridge_js_export_t *js_exports;
    qjsi_bridge_js_listener_t *js_listeners;
} qjsi_bridge_live_t;

struct qjsi_native_module {
    qjsi_runtime_t *runtime;
    char *name;
    atomic_uint references;
    qjsi_bridge_slot_t *slots;
    qjsi_bridge_handler_t *handlers;
};

struct qjsi_native_deferred {
    qjsi_runtime_t *runtime;
    atomic_bool settled;
    qjsi_value_t *resolve;
    qjsi_value_t *reject;
};

typedef struct qjsi_bridge_fn_data {
    qjsi_native_module_t *module;
    qjsi_bridge_slot_t *slot;
} qjsi_bridge_fn_data_t;

typedef struct qjsi_bridge_helper_data {
    qjsi_native_module_t *module;
} qjsi_bridge_helper_data_t;

static bool qjsi_bridge_is_reserved_name(const char *name) {
    return name == NULL || name[0] == '\0' ||
        strncmp(name, "__", 2) == 0 ||
        strcmp(name, "export") == 0 ||
        strcmp(name, "emit") == 0 ||
        strcmp(name, "addListener") == 0 ||
        strcmp(name, "removeListener") == 0;
}

static void qjsi_bridge_slot_free_node(
    qjsi_bridge_slot_t *slot, bool run_finalize) {
    if (slot == NULL) {
        return;
    }
    if (run_finalize && slot->finalize != NULL) {
        slot->finalize(slot->user_data);
    }
    free(slot->name);
    free(slot->string_value);
    free(slot);
}

static void qjsi_bridge_slot_free(qjsi_bridge_slot_t *slot) {
    while (slot != NULL) {
        qjsi_bridge_slot_t *next = slot->next;
        qjsi_bridge_slot_free_node(slot, true);
        slot = next;
    }
}

static void qjsi_bridge_handler_free(qjsi_bridge_handler_t *handler) {
    while (handler != NULL) {
        qjsi_bridge_handler_t *next = handler->next;
        if (handler->finalize != NULL) {
            handler->finalize(handler->user_data);
        }
        free(handler->event);
        free(handler);
        handler = next;
    }
}

static void qjsi_bridge_live_free(qjsi_runtime_t *runtime, void *opaque) {
    (void)runtime;
    qjsi_bridge_live_t *live = opaque;
    if (live == NULL) {
        return;
    }
    qjsi_bridge_js_export_t *js_export = live->js_exports;
    while (js_export != NULL) {
        qjsi_bridge_js_export_t *next = js_export->next;
        free(js_export->name);
        qjsi_value_release(js_export->function);
        free(js_export);
        js_export = next;
    }
    qjsi_bridge_js_listener_t *listener = live->js_listeners;
    while (listener != NULL) {
        qjsi_bridge_js_listener_t *next = listener->next;
        free(listener->event);
        qjsi_value_release(listener->function);
        free(listener);
        listener = next;
    }
    free(live);
}

static qjsi_bridge_live_t *qjsi_bridge_live_for(
    qjsi_runtime_t *runtime, qjsi_native_module_t *module) {
    qjsi_native_module_entry_t *entry =
        qjsi_native_module_find_entry(runtime, module->name);
    if (entry == NULL) {
        return NULL;
    }
    return entry->bridge_live;
}

static qjsi_status_t qjsi_bridge_ensure_live(
    qjsi_runtime_t *runtime,
    qjsi_native_module_t *module,
    qjsi_bridge_live_t **out_live) {
    qjsi_native_module_entry_t *entry =
        qjsi_native_module_find_entry(runtime, module->name);
    if (entry == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    if (entry->bridge_live == NULL) {
        qjsi_bridge_live_t *live = calloc(1, sizeof(*live));
        if (live == NULL) {
            return QJSI_ERROR_OUT_OF_MEMORY;
        }
        live->module = module;
        entry->bridge_live = live;
        entry->bridge_live_free = qjsi_bridge_live_free;
    }
    *out_live = entry->bridge_live;
    return QJSI_OK;
}

static void qjsi_bridge_module_destroy(qjsi_native_module_t *module) {
    if (module == NULL) {
        return;
    }
    qjsi_bridge_slot_free(module->slots);
    qjsi_bridge_handler_free(module->handlers);
    free(module->name);
    free(module);
}

static void qjsi_bridge_module_finalize(void *user_data) {
    qjsi_native_module_release(user_data);
}

static bool qjsi_bridge_module_is_loaded(qjsi_native_module_t *module) {
    qjsi_native_module_entry_t *entry =
        qjsi_native_module_find_entry(module->runtime, module->name);
    return entry != NULL && entry->has_exports;
}

static qjsi_status_t qjsi_bridge_snapshot_value(
    qjsi_value_t *value, qjsi_bridge_slot_t *slot) {
    slot->value_type = qjsi_value_type(value);
    switch (slot->value_type) {
        case QJSI_TYPE_UNDEFINED:
        case QJSI_TYPE_NULL:
            return QJSI_OK;
        case QJSI_TYPE_BOOL:
            return qjsi_to_bool(value, &slot->bool_value);
        case QJSI_TYPE_NUMBER:
            return qjsi_to_number(value, &slot->number_value);
        case QJSI_TYPE_STRING: {
            char *text = NULL;
            qjsi_status_t status = qjsi_to_string(value, &text, NULL);
            if (status != QJSI_OK) {
                return status;
            }
            slot->string_value = text;
            return QJSI_OK;
        }
        case QJSI_TYPE_OBJECT:
        case QJSI_TYPE_FUNCTION:
        default:
            return QJSI_ERROR_TYPE;
    }
}

static qjsi_status_t qjsi_bridge_materialize_value(
    qjsi_runtime_t *runtime,
    const qjsi_bridge_slot_t *slot,
    qjsi_value_t **out_value) {
    switch (slot->value_type) {
        case QJSI_TYPE_UNDEFINED:
            return qjsi_new_undefined(runtime, out_value);
        case QJSI_TYPE_NULL:
            return qjsi_new_null(runtime, out_value);
        case QJSI_TYPE_BOOL:
            return qjsi_new_bool(runtime, slot->bool_value, out_value);
        case QJSI_TYPE_NUMBER:
            return qjsi_new_number(runtime, slot->number_value, out_value);
        case QJSI_TYPE_STRING:
            return qjsi_new_string(runtime, slot->string_value, out_value);
        default:
            return QJSI_ERROR_TYPE;
    }
}

static qjsi_value_t *qjsi_bridge_async_trampoline(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    qjsi_bridge_fn_data_t *data = user_data;
    JSContext *context = runtime->context;
    JSValue resolving[2];
    JSValue promise = JS_NewPromiseCapability(context, resolving);
    if (JS_IsException(promise)) {
        qjsi_internal_capture_exception(runtime);
        return NULL;
    }

    qjsi_native_deferred_t *deferred = calloc(1, sizeof(*deferred));
    if (deferred == NULL) {
        JS_FreeValue(context, resolving[0]);
        JS_FreeValue(context, resolving[1]);
        JS_FreeValue(context, promise);
        return NULL;
    }
    deferred->runtime = runtime;
    atomic_store(&deferred->settled, false);
    deferred->resolve = qjsi_internal_wrap(runtime, resolving[0]);
    deferred->reject = qjsi_internal_wrap(runtime, resolving[1]);
    if (deferred->resolve == NULL || deferred->reject == NULL) {
        qjsi_value_release(deferred->resolve);
        qjsi_value_release(deferred->reject);
        free(deferred);
        JS_FreeValue(context, promise);
        return NULL;
    }

    data->slot->async_fn(
        runtime, data->module, argc, argv, deferred, data->slot->user_data);
    return qjsi_internal_wrap(runtime, promise);
}

static qjsi_value_t *qjsi_bridge_sync_trampoline(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    qjsi_bridge_fn_data_t *data = user_data;
    return data->slot->sync_fn(
        runtime, this_value, argc, argv, data->slot->user_data);
}

static void qjsi_bridge_fn_data_finalize(void *user_data) {
    free(user_data);
}

static qjsi_value_t *qjsi_bridge_add_listener(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    qjsi_bridge_helper_data_t *helper = user_data;
    if (argc < 2) {
        return NULL;
    }
    char *event = NULL;
    if (qjsi_to_string(argv[0], &event, NULL) != QJSI_OK) {
        return NULL;
    }
    qjsi_bridge_live_t *live = NULL;
    if (qjsi_bridge_ensure_live(runtime, helper->module, &live) != QJSI_OK) {
        qjsi_string_free(event);
        return NULL;
    }
    qjsi_bridge_js_listener_t *listener = calloc(1, sizeof(*listener));
    if (listener == NULL) {
        qjsi_string_free(event);
        return NULL;
    }
    listener->event = event;
    listener->function = qjsi_value_retain(argv[1]);
    listener->next = live->js_listeners;
    live->js_listeners = listener;
    return NULL;
}

static qjsi_value_t *qjsi_bridge_remove_listener(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    qjsi_bridge_helper_data_t *helper = user_data;
    if (argc < 2) {
        return NULL;
    }
    char *event = NULL;
    if (qjsi_to_string(argv[0], &event, NULL) != QJSI_OK) {
        return NULL;
    }
    qjsi_bridge_live_t *live = qjsi_bridge_live_for(runtime, helper->module);
    if (live == NULL) {
        qjsi_string_free(event);
        return NULL;
    }
    qjsi_bridge_js_listener_t **link = &live->js_listeners;
    while (*link != NULL) {
        qjsi_bridge_js_listener_t *listener = *link;
        if (strcmp(listener->event, event) == 0 &&
            JS_IsSameValue(
                runtime->context, listener->function->value, argv[1]->value)) {
            *link = listener->next;
            free(listener->event);
            qjsi_value_release(listener->function);
            free(listener);
            break;
        }
        link = &listener->next;
    }
    qjsi_string_free(event);
    return NULL;
}

static qjsi_value_t *qjsi_bridge_emit_to_native(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    qjsi_bridge_helper_data_t *helper = user_data;
    if (argc < 1) {
        return NULL;
    }
    char *event = NULL;
    if (qjsi_to_string(argv[0], &event, NULL) != QJSI_OK) {
        return NULL;
    }
    qjsi_value_t *payload = argc > 1 ? argv[1] : NULL;
    for (qjsi_bridge_handler_t *handler = helper->module->handlers;
         handler != NULL;
         handler = handler->next) {
        if (strcmp(handler->event, event) == 0) {
            handler->callback(
                runtime, helper->module, event, payload, handler->user_data);
        }
    }
    qjsi_string_free(event);
    return NULL;
}

static qjsi_value_t *qjsi_bridge_export_js(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    qjsi_bridge_helper_data_t *helper = user_data;
    if (argc < 2) {
        return NULL;
    }
    char *name = NULL;
    if (qjsi_to_string(argv[0], &name, NULL) != QJSI_OK) {
        return NULL;
    }
    qjsi_bridge_live_t *live = NULL;
    if (qjsi_bridge_ensure_live(runtime, helper->module, &live) != QJSI_OK) {
        qjsi_string_free(name);
        return NULL;
    }
    qjsi_bridge_js_export_t **link = &live->js_exports;
    while (*link != NULL) {
        if (strcmp((*link)->name, name) == 0) {
            qjsi_bridge_js_export_t *existing = *link;
            *link = existing->next;
            free(existing->name);
            qjsi_value_release(existing->function);
            free(existing);
            break;
        }
        link = &(*link)->next;
    }
    qjsi_bridge_js_export_t *entry = calloc(1, sizeof(*entry));
    if (entry == NULL) {
        qjsi_string_free(name);
        return NULL;
    }
    entry->name = name;
    entry->function = qjsi_value_retain(argv[1]);
    entry->next = live->js_exports;
    live->js_exports = entry;
    return NULL;
}

static qjsi_status_t qjsi_bridge_attach_helper(
    qjsi_runtime_t *runtime,
    qjsi_value_t *internals,
    qjsi_native_module_t *module,
    const char *name,
    int32_t length,
    qjsi_host_function_fn callback) {
    qjsi_bridge_helper_data_t *data = calloc(1, sizeof(*data));
    if (data == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    data->module = module;
    qjsi_value_t *function = NULL;
    qjsi_status_t status = qjsi_new_host_function(
        runtime,
        name,
        length,
        callback,
        data,
        qjsi_bridge_fn_data_finalize,
        &function);
    if (status != QJSI_OK) {
        free(data);
        return status;
    }
    status = qjsi_set_property(internals, name, function);
    qjsi_value_release(function);
    return status;
}

static qjsi_status_t qjsi_bridge_populate(
    qjsi_runtime_t *runtime,
    qjsi_value_t *internals,
    void *user_data) {
    qjsi_native_module_t *module = user_data;
    qjsi_bridge_live_t *live = NULL;
    qjsi_status_t status = qjsi_bridge_ensure_live(runtime, module, &live);
    if (status != QJSI_OK) {
        return status;
    }

    for (qjsi_bridge_slot_t *slot = module->slots; slot != NULL; slot = slot->next) {
        if (slot->kind == QJSI_BRIDGE_SLOT_VALUE) {
            qjsi_value_t *value = NULL;
            status = qjsi_bridge_materialize_value(runtime, slot, &value);
            if (status != QJSI_OK) {
                return status;
            }
            status = qjsi_set_property(internals, slot->name, value);
            qjsi_value_release(value);
            if (status != QJSI_OK) {
                return status;
            }
            continue;
        }

        qjsi_bridge_fn_data_t *data = calloc(1, sizeof(*data));
        if (data == NULL) {
            return QJSI_ERROR_OUT_OF_MEMORY;
        }
        data->module = module;
        data->slot = slot;
        qjsi_value_t *function = NULL;
        status = qjsi_new_host_function(
            runtime,
            slot->name,
            slot->length,
            slot->kind == QJSI_BRIDGE_SLOT_ASYNC
                ? qjsi_bridge_async_trampoline
                : qjsi_bridge_sync_trampoline,
            data,
            qjsi_bridge_fn_data_finalize,
            &function);
        if (status != QJSI_OK) {
            free(data);
            return status;
        }
        status = qjsi_set_property(internals, slot->name, function);
        qjsi_value_release(function);
        if (status != QJSI_OK) {
            return status;
        }
    }

    status = qjsi_bridge_attach_helper(
        runtime, internals, module, "__addListener", 2, qjsi_bridge_add_listener);
    if (status != QJSI_OK) {
        return status;
    }
    status = qjsi_bridge_attach_helper(
        runtime,
        internals,
        module,
        "__removeListener",
        2,
        qjsi_bridge_remove_listener);
    if (status != QJSI_OK) {
        return status;
    }
    status = qjsi_bridge_attach_helper(
        runtime, internals, module, "__emitToNative", 2, qjsi_bridge_emit_to_native);
    if (status != QJSI_OK) {
        return status;
    }
    return qjsi_bridge_attach_helper(
        runtime, internals, module, "__exportJs", 2, qjsi_bridge_export_js);
}

typedef struct qjsi_native_module_create_data {
    const char *name;
    qjsi_native_module_t **out_module;
} qjsi_native_module_create_data_t;

static qjsi_status_t qjsi_native_module_create_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_native_module_create_data_t *data = opaque;
    if (data->name == NULL || data->name[0] == '\0' || data->out_module == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }

    qjsi_native_module_t *module = calloc(1, sizeof(*module));
    if (module == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    module->runtime = runtime;
    module->name = strdup(data->name);
    if (module->name == NULL) {
        free(module);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    atomic_store(&module->references, 2);

    qjsi_native_module_def_t def = {
        .name = module->name,
        .populate_internals = qjsi_bridge_populate,
        .bootstrap_js = qjsi_bridge_bootstrap,
        .user_data = module,
        .finalize = qjsi_bridge_module_finalize,
    };
    qjsi_status_t status = qjsi_runtime_register_native_module(runtime, &def);
    if (status != QJSI_OK) {
        qjsi_bridge_module_destroy(module);
        return status;
    }
    *data->out_module = module;
    return QJSI_OK;
}

qjsi_status_t qjsi_native_module_create(
    qjsi_runtime_t *runtime,
    const char *name,
    qjsi_native_module_t **out_module) {
    if (runtime == NULL || name == NULL || out_module == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    *out_module = NULL;
    qjsi_native_module_create_data_t data = {
        .name = name,
        .out_module = out_module,
    };
    return qjsi_internal_dispatch(runtime, qjsi_native_module_create_task, &data);
}

static qjsi_status_t qjsi_bridge_add_slot(
    qjsi_native_module_t *module, qjsi_bridge_slot_t *slot) {
    if (module == NULL || slot == NULL || qjsi_bridge_is_reserved_name(slot->name)) {
        qjsi_bridge_slot_free_node(slot, false);
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    if (qjsi_bridge_module_is_loaded(module)) {
        qjsi_bridge_slot_free_node(slot, false);
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    for (qjsi_bridge_slot_t *existing = module->slots; existing != NULL;
         existing = existing->next) {
        if (strcmp(existing->name, slot->name) == 0) {
            qjsi_bridge_slot_free_node(slot, false);
            return QJSI_ERROR_INVALID_ARGUMENT;
        }
    }
    slot->next = module->slots;
    module->slots = slot;
    return QJSI_OK;
}

typedef struct qjsi_bridge_export_value_data {
    qjsi_native_module_t *module;
    const char *name;
    qjsi_value_t *value;
} qjsi_bridge_export_value_data_t;

static qjsi_status_t qjsi_native_module_export_value_task(
    qjsi_runtime_t *runtime, void *opaque) {
    (void)runtime;
    qjsi_bridge_export_value_data_t *data = opaque;
    qjsi_bridge_slot_t *slot = calloc(1, sizeof(*slot));
    if (slot == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    slot->kind = QJSI_BRIDGE_SLOT_VALUE;
    slot->name = strdup(data->name == NULL ? "" : data->name);
    if (slot->name == NULL) {
        free(slot);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    qjsi_status_t status = qjsi_bridge_snapshot_value(data->value, slot);
    if (status != QJSI_OK) {
        free(slot->name);
        free(slot);
        return status;
    }
    return qjsi_bridge_add_slot(data->module, slot);
}

qjsi_status_t qjsi_native_module_export_value(
    qjsi_native_module_t *module,
    const char *name,
    qjsi_value_t *value) {
    if (module == NULL || name == NULL || value == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_bridge_export_value_data_t data = {
        .module = module,
        .name = name,
        .value = value,
    };
    return qjsi_internal_dispatch(
        module->runtime, qjsi_native_module_export_value_task, &data);
}

typedef struct qjsi_bridge_export_function_data {
    qjsi_native_module_t *module;
    const char *name;
    int32_t length;
    qjsi_host_function_fn callback;
    qjsi_native_async_fn async_callback;
    bool async;
    void *user_data;
    qjsi_host_object_finalize_fn finalize;
} qjsi_bridge_export_function_data_t;

static qjsi_status_t qjsi_native_module_export_function_task(
    qjsi_runtime_t *runtime, void *opaque) {
    (void)runtime;
    qjsi_bridge_export_function_data_t *data = opaque;
    qjsi_bridge_slot_t *slot = calloc(1, sizeof(*slot));
    if (slot == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    slot->kind = data->async ? QJSI_BRIDGE_SLOT_ASYNC : QJSI_BRIDGE_SLOT_FUNCTION;
    slot->name = strdup(data->name == NULL ? "" : data->name);
    if (slot->name == NULL) {
        free(slot);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    slot->length = data->length;
    slot->sync_fn = data->callback;
    slot->async_fn = data->async_callback;
    slot->user_data = data->user_data;
    slot->finalize = data->finalize;
    return qjsi_bridge_add_slot(data->module, slot);
}

qjsi_status_t qjsi_native_module_export_function(
    qjsi_native_module_t *module,
    const char *name,
    int32_t length,
    qjsi_host_function_fn callback,
    void *user_data,
    qjsi_host_object_finalize_fn finalize) {
    if (module == NULL || name == NULL || callback == NULL || length < 0) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_bridge_export_function_data_t data = {
        .module = module,
        .name = name,
        .length = length,
        .callback = callback,
        .user_data = user_data,
        .finalize = finalize,
        .async = false,
    };
    return qjsi_internal_dispatch(
        module->runtime, qjsi_native_module_export_function_task, &data);
}

qjsi_status_t qjsi_native_module_export_async(
    qjsi_native_module_t *module,
    const char *name,
    int32_t length,
    qjsi_native_async_fn callback,
    void *user_data,
    qjsi_host_object_finalize_fn finalize) {
    if (module == NULL || name == NULL || callback == NULL || length < 0) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_bridge_export_function_data_t data = {
        .module = module,
        .name = name,
        .length = length,
        .async_callback = callback,
        .user_data = user_data,
        .finalize = finalize,
        .async = true,
    };
    return qjsi_internal_dispatch(
        module->runtime, qjsi_native_module_export_function_task, &data);
}

typedef struct qjsi_bridge_on_data {
    qjsi_native_module_t *module;
    const char *event;
    qjsi_native_event_fn callback;
    void *user_data;
    qjsi_host_object_finalize_fn finalize;
} qjsi_bridge_on_data_t;

static qjsi_status_t qjsi_native_module_on_task(
    qjsi_runtime_t *runtime, void *opaque) {
    (void)runtime;
    qjsi_bridge_on_data_t *data = opaque;
    if (data->event == NULL || data->event[0] == '\0' || data->callback == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_bridge_handler_t *handler = calloc(1, sizeof(*handler));
    if (handler == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    handler->event = strdup(data->event);
    if (handler->event == NULL) {
        free(handler);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    handler->callback = data->callback;
    handler->user_data = data->user_data;
    handler->finalize = data->finalize;
    handler->next = data->module->handlers;
    data->module->handlers = handler;
    return QJSI_OK;
}

qjsi_status_t qjsi_native_module_on(
    qjsi_native_module_t *module,
    const char *event,
    qjsi_native_event_fn callback,
    void *user_data,
    qjsi_host_object_finalize_fn finalize) {
    if (module == NULL || event == NULL || callback == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_bridge_on_data_t data = {
        .module = module,
        .event = event,
        .callback = callback,
        .user_data = user_data,
        .finalize = finalize,
    };
    return qjsi_internal_dispatch(module->runtime, qjsi_native_module_on_task, &data);
}

typedef struct qjsi_bridge_emit_data {
    qjsi_native_module_t *module;
    const char *event;
    qjsi_value_t *payload;
} qjsi_bridge_emit_data_t;

static qjsi_status_t qjsi_native_module_emit_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_bridge_emit_data_t *data = opaque;
    if (data->event == NULL || data->event[0] == '\0') {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_bridge_live_t *live = qjsi_bridge_live_for(runtime, data->module);
    if (live == NULL) {
        return QJSI_OK;
    }
    for (qjsi_bridge_js_listener_t *listener = live->js_listeners; listener != NULL;
         listener = listener->next) {
        if (strcmp(listener->event, data->event) != 0) {
            continue;
        }
        qjsi_value_t *argv[1];
        size_t argc = 0;
        if (data->payload != NULL) {
            argv[0] = data->payload;
            argc = 1;
        }
        qjsi_status_t status = qjsi_call(
            listener->function, NULL, argc, argc > 0 ? argv : NULL, NULL);
        if (status != QJSI_OK) {
            return status;
        }
    }
    return QJSI_OK;
}

qjsi_status_t qjsi_native_module_emit(
    qjsi_native_module_t *module,
    const char *event,
    qjsi_value_t *payload) {
    if (module == NULL || event == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_bridge_emit_data_t data = {
        .module = module,
        .event = event,
        .payload = payload,
    };
    return qjsi_internal_dispatch(
        module->runtime, qjsi_native_module_emit_task, &data);
}

static qjsi_value_t *qjsi_bridge_find_js_export(
    qjsi_bridge_live_t *live, const char *name) {
    if (live == NULL || name == NULL) {
        return NULL;
    }
    for (qjsi_bridge_js_export_t *entry = live->js_exports; entry != NULL;
         entry = entry->next) {
        if (strcmp(entry->name, name) == 0) {
            return entry->function;
        }
    }
    return NULL;
}

typedef struct qjsi_bridge_call_data {
    qjsi_native_module_t *module;
    const char *name;
    size_t argc;
    qjsi_value_t *const *argv;
    qjsi_value_t **out_value;
} qjsi_bridge_call_data_t;

static qjsi_status_t qjsi_native_module_call_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_bridge_call_data_t *data = opaque;
    qjsi_bridge_live_t *live = qjsi_bridge_live_for(runtime, data->module);
    qjsi_value_t *function = qjsi_bridge_find_js_export(live, data->name);
    if (function == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    return qjsi_call(
        function, NULL, data->argc, data->argv, data->out_value);
}

qjsi_status_t qjsi_native_module_call(
    qjsi_native_module_t *module,
    const char *name,
    size_t argc,
    qjsi_value_t *const *argv,
    qjsi_value_t **out_value) {
    if (module == NULL || name == NULL || (argc > 0 && argv == NULL)) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    if (out_value != NULL) {
        *out_value = NULL;
    }
    qjsi_bridge_call_data_t data = {
        .module = module,
        .name = name,
        .argc = argc,
        .argv = argv,
        .out_value = out_value,
    };
    return qjsi_internal_dispatch(
        module->runtime, qjsi_native_module_call_task, &data);
}

typedef struct qjsi_bridge_call_async_state {
    qjsi_native_module_t *module;
    qjsi_native_async_result_fn callback;
    void *user_data;
    atomic_uint refs;
} qjsi_bridge_call_async_state_t;

static void qjsi_bridge_call_async_state_finalize(void *user_data) {
    qjsi_bridge_call_async_state_t *state = user_data;
    if (state == NULL) {
        return;
    }
    if (atomic_fetch_sub(&state->refs, 1) == 1) {
        free(state);
    }
}

static qjsi_value_t *qjsi_bridge_call_async_fulfilled(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    qjsi_bridge_call_async_state_t *state = user_data;
    qjsi_value_t *value = NULL;
    if (argc > 0 && argv[0] != NULL) {
        value = qjsi_value_retain(argv[0]);
    }
    state->callback(runtime, state->module, value, NULL, state->user_data);
    return NULL;
}

static qjsi_value_t *qjsi_bridge_call_async_rejected(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    qjsi_bridge_call_async_state_t *state = user_data;
    char *message = NULL;
    if (argc > 0 && argv[0] != NULL) {
        qjsi_to_string(argv[0], &message, NULL);
    }
    state->callback(
        runtime,
        state->module,
        NULL,
        message == NULL ? "Promise rejected" : message,
        state->user_data);
    qjsi_string_free(message);
    return NULL;
}

typedef struct qjsi_bridge_call_async_data {
    qjsi_native_module_t *module;
    const char *name;
    size_t argc;
    qjsi_value_t *const *argv;
    qjsi_native_async_result_fn callback;
    void *user_data;
} qjsi_bridge_call_async_data_t;

static qjsi_status_t qjsi_native_module_call_async_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_bridge_call_async_data_t *data = opaque;
    qjsi_bridge_live_t *live = qjsi_bridge_live_for(runtime, data->module);
    qjsi_value_t *function = qjsi_bridge_find_js_export(live, data->name);
    if (function == NULL) {
        data->callback(
            runtime,
            data->module,
            NULL,
            "native module JS export is missing",
            data->user_data);
        return QJSI_OK;
    }

    qjsi_value_t *result = NULL;
    qjsi_status_t status = qjsi_call(
        function, NULL, data->argc, data->argv, &result);
    if (status != QJSI_OK) {
        data->callback(
            runtime,
            data->module,
            NULL,
            qjsi_last_exception(runtime) == NULL
                ? qjsi_status_string(status)
                : qjsi_last_exception(runtime),
            data->user_data);
        return QJSI_OK;
    }

    if (result == NULL || !JS_IsPromise(result->value)) {
        data->callback(runtime, data->module, result, NULL, data->user_data);
        return QJSI_OK;
    }

    qjsi_bridge_call_async_state_t *state = calloc(1, sizeof(*state));
    if (state == NULL) {
        qjsi_value_release(result);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    state->module = data->module;
    state->callback = data->callback;
    state->user_data = data->user_data;
    atomic_store(&state->refs, 2);

    qjsi_value_t *on_fulfilled = NULL;
    qjsi_value_t *on_rejected = NULL;
    status = qjsi_new_host_function(
        runtime,
        "onFulfilled",
        1,
        qjsi_bridge_call_async_fulfilled,
        state,
        qjsi_bridge_call_async_state_finalize,
        &on_fulfilled);
    if (status != QJSI_OK) {
        free(state);
        qjsi_value_release(result);
        return status;
    }
    status = qjsi_new_host_function(
        runtime,
        "onRejected",
        1,
        qjsi_bridge_call_async_rejected,
        state,
        qjsi_bridge_call_async_state_finalize,
        &on_rejected);
    if (status != QJSI_OK) {
        atomic_store(&state->refs, 1);
        qjsi_value_release(on_fulfilled);
        qjsi_value_release(result);
        return status;
    }

    qjsi_value_t *then_fn = NULL;
    status = qjsi_get_property(result, "then", &then_fn);
    if (status != QJSI_OK) {
        qjsi_value_release(on_fulfilled);
        qjsi_value_release(on_rejected);
        qjsi_value_release(result);
        return status;
    }
    qjsi_value_t *then_args[2] = {on_fulfilled, on_rejected};
    status = qjsi_call(then_fn, result, 2, then_args, NULL);
    qjsi_value_release(then_fn);
    qjsi_value_release(on_fulfilled);
    qjsi_value_release(on_rejected);
    qjsi_value_release(result);
    return status;
}

qjsi_status_t qjsi_native_module_call_async(
    qjsi_native_module_t *module,
    const char *name,
    size_t argc,
    qjsi_value_t *const *argv,
    qjsi_native_async_result_fn callback,
    void *user_data) {
    if (module == NULL || name == NULL || callback == NULL ||
        (argc > 0 && argv == NULL)) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_bridge_call_async_data_t data = {
        .module = module,
        .name = name,
        .argc = argc,
        .argv = argv,
        .callback = callback,
        .user_data = user_data,
    };
    return qjsi_internal_dispatch(
        module->runtime, qjsi_native_module_call_async_task, &data);
}

typedef struct qjsi_deferred_settle_data {
    qjsi_native_deferred_t *deferred;
    bool reject;
    qjsi_value_t *value;
    char *message;
} qjsi_deferred_settle_data_t;

static void qjsi_deferred_settle_destroy(void *opaque) {
    qjsi_deferred_settle_data_t *data = opaque;
    if (data == NULL) {
        return;
    }
    qjsi_value_release(data->value);
    free(data->message);
    free(data);
}

static qjsi_status_t qjsi_deferred_settle_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_deferred_settle_data_t *data = opaque;
    qjsi_native_deferred_t *deferred = data->deferred;
    if (deferred == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&deferred->settled, &expected, true)) {
        return QJSI_OK;
    }

    qjsi_value_t *fn = data->reject ? deferred->reject : deferred->resolve;
    qjsi_value_t *arg = NULL;
    qjsi_status_t status = QJSI_OK;
    if (data->reject) {
        status = qjsi_new_string(
            runtime,
            data->message == NULL ? "rejected" : data->message,
            &arg);
    } else if (data->value != NULL) {
        arg = qjsi_value_retain(data->value);
    } else {
        status = qjsi_new_undefined(runtime, &arg);
    }
    if (status != QJSI_OK) {
        qjsi_value_release(deferred->resolve);
        qjsi_value_release(deferred->reject);
        free(deferred);
        return status;
    }
    status = qjsi_call(fn, NULL, arg == NULL ? 0 : 1, arg == NULL ? NULL : &arg, NULL);
    qjsi_value_release(arg);
    qjsi_value_release(deferred->resolve);
    qjsi_value_release(deferred->reject);
    free(deferred);
    return status;
}

qjsi_status_t qjsi_native_deferred_resolve(
    qjsi_native_deferred_t *deferred,
    qjsi_value_t *value) {
    if (deferred == NULL || deferred->runtime == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_deferred_settle_data_t *data = calloc(1, sizeof(*data));
    if (data == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    data->deferred = deferred;
    data->reject = false;
    data->value = value == NULL ? NULL : qjsi_value_retain(value);
    return qjsi_internal_post(
        deferred->runtime,
        qjsi_deferred_settle_task,
        data,
        qjsi_deferred_settle_destroy,
        NULL);
}

qjsi_status_t qjsi_native_deferred_reject(
    qjsi_native_deferred_t *deferred,
    const char *message) {
    if (deferred == NULL || deferred->runtime == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_deferred_settle_data_t *data = calloc(1, sizeof(*data));
    if (data == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    data->deferred = deferred;
    data->reject = true;
    data->message = strdup(message == NULL ? "rejected" : message);
    if (data->message == NULL) {
        free(data);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    return qjsi_internal_post(
        deferred->runtime,
        qjsi_deferred_settle_task,
        data,
        qjsi_deferred_settle_destroy,
        NULL);
}

void qjsi_native_module_release(qjsi_native_module_t *module) {
    if (module == NULL) {
        return;
    }
    unsigned previous = atomic_fetch_sub(&module->references, 1);
    if (previous == 1) {
        qjsi_bridge_module_destroy(module);
    }
}
