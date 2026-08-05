#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void qjsi_native_module_entry_clear_exports(
    qjsi_runtime_t *runtime, qjsi_native_module_entry_t *entry) {
    if (entry == NULL || !entry->has_exports) {
        return;
    }
    if (runtime != NULL && runtime->context != NULL) {
        JS_FreeValue(runtime->context, entry->exports);
    }
    entry->exports = JS_UNDEFINED;
    entry->has_exports = false;
}

static void qjsi_native_module_entry_free(
    qjsi_runtime_t *runtime, qjsi_native_module_entry_t *entry) {
    if (entry == NULL) {
        return;
    }
    qjsi_native_module_entry_clear_exports(runtime, entry);
    if (entry->bridge_live_free != NULL && entry->bridge_live != NULL) {
        entry->bridge_live_free(runtime, entry->bridge_live);
        entry->bridge_live = NULL;
        entry->bridge_live_free = NULL;
    }
    if (entry->owns_finalize && entry->finalize != NULL) {
        entry->finalize(entry->user_data);
    }
    free(entry->name);
    free(entry);
}

qjsi_native_module_entry_t *qjsi_native_module_find_entry(
    qjsi_runtime_t *runtime, const char *name) {
    if (runtime == NULL || name == NULL) {
        return NULL;
    }
    for (qjsi_native_module_entry_t *entry = runtime->native_modules;
         entry != NULL;
         entry = entry->next) {
        if (strcmp(entry->name, name) == 0) {
            return entry;
        }
    }
    return NULL;
}

static qjsi_native_module_entry_t *qjsi_native_module_find(
    qjsi_runtime_t *runtime, const char *name) {
    return qjsi_native_module_find_entry(runtime, name);
}

static qjsi_status_t qjsi_native_module_entry_copy(
    const qjsi_native_module_entry_t *source,
    qjsi_native_module_entry_t **out_entry) {
    qjsi_native_module_entry_t *entry = calloc(1, sizeof(*entry));
    if (entry == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    entry->name = strdup(source->name);
    if (entry->name == NULL) {
        free(entry);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    entry->populate = source->populate;
    entry->user_data = source->user_data;
    entry->finalize = source->finalize;
    entry->owns_finalize = false;
    *out_entry = entry;
    return QJSI_OK;
}

static qjsi_status_t qjsi_native_module_activate(
    qjsi_runtime_t *runtime,
    qjsi_native_module_entry_t *entry,
    JSValue *out_exports) {
    if (runtime == NULL || runtime->context == NULL || entry == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }

    JSContext *context = runtime->context;
    if (entry->has_exports) {
        if (out_exports != NULL) {
            *out_exports = JS_DupValue(context, entry->exports);
        }
        return QJSI_OK;
    }

    JSValue exports = JS_NewObject(context);
    if (JS_IsException(exports)) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }

    if (entry->populate != NULL) {
        qjsi_value_t *wrapped =
            qjsi_internal_wrap(runtime, JS_DupValue(context, exports));
        if (wrapped == NULL) {
            JS_FreeValue(context, exports);
            return QJSI_ERROR_OUT_OF_MEMORY;
        }
        qjsi_status_t status =
            entry->populate(runtime, wrapped, entry->user_data);
        qjsi_value_release(wrapped);
        if (status != QJSI_OK) {
            JS_FreeValue(context, exports);
            return status;
        }
    }

    entry->exports = JS_DupValue(context, exports);
    entry->has_exports = true;
    if (out_exports != NULL) {
        *out_exports = exports;
    } else {
        JS_FreeValue(context, exports);
    }
    return QJSI_OK;
}

static JSValue qjsi_load_native_module(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv) {
    (void)this_value;
    qjsi_runtime_t *runtime = JS_GetContextOpaque(context);
    if (runtime == NULL) {
        return JS_ThrowInternalError(context, "runtime is unavailable");
    }
    if (argc < 1) {
        return JS_ThrowTypeError(context, "loadNativeModule requires a name");
    }

    const char *name = JS_ToCString(context, argv[0]);
    if (name == NULL) {
        return JS_EXCEPTION;
    }

    qjsi_native_module_entry_t *entry = qjsi_native_module_find(runtime, name);
    if (entry == NULL) {
        JSValue error = JS_ThrowReferenceError(
            context, "native module '%s' is not registered", name);
        JS_FreeCString(context, name);
        return error;
    }
    JS_FreeCString(context, name);

    JSValue exports = JS_UNDEFINED;
    qjsi_status_t status = qjsi_native_module_activate(runtime, entry, &exports);
    if (status != QJSI_OK) {
        if (status == QJSI_ERROR_OUT_OF_MEMORY) {
            return JS_ThrowOutOfMemory(context);
        }
        if (!JS_HasException(context)) {
            return JS_ThrowInternalError(
                context, "failed to activate native module");
        }
        return JS_EXCEPTION;
    }
    return exports;
}

static qjsi_status_t qjsi_native_modules_install_task(
    qjsi_runtime_t *runtime, void *opaque) {
    (void)opaque;
    if (runtime->load_native_module_installed) {
        return QJSI_OK;
    }
    JSValue global = JS_GetGlobalObject(runtime->context);
    JSValue function = JS_NewCFunction(
        runtime->context, qjsi_load_native_module, "loadNativeModule", 1);
    if (JS_IsException(function)) {
        JS_FreeValue(runtime->context, global);
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    int result = JS_SetPropertyStr(
        runtime->context, global, "loadNativeModule", function);
    JS_FreeValue(runtime->context, global);
    if (result < 0) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    runtime->load_native_module_installed = true;
    return QJSI_OK;
}

QJSI_API qjsi_status_t qjsi_native_modules_install(qjsi_runtime_t *runtime) {
    if (runtime == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    return qjsi_internal_dispatch(
        runtime, qjsi_native_modules_install_task, NULL);
}

void qjsi_native_modules_cleanup(qjsi_runtime_t *runtime) {
    if (runtime == NULL) {
        return;
    }
    qjsi_native_module_entry_t *entry = runtime->native_modules;
    runtime->native_modules = NULL;
    while (entry != NULL) {
        qjsi_native_module_entry_t *next = entry->next;
        qjsi_native_module_entry_free(runtime, entry);
        entry = next;
    }
}

qjsi_status_t qjsi_native_modules_inherit(
    qjsi_runtime_t *child, const qjsi_runtime_t *parent) {
    if (child == NULL || parent == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    for (const qjsi_native_module_entry_t *source = parent->native_modules;
         source != NULL;
         source = source->next) {
        if (qjsi_native_module_find(child, source->name) != NULL) {
            continue;
        }
        qjsi_native_module_entry_t *copy = NULL;
        qjsi_status_t status = qjsi_native_module_entry_copy(source, &copy);
        if (status != QJSI_OK) {
            return status;
        }
        copy->next = child->native_modules;
        child->native_modules = copy;
    }
    return QJSI_OK;
}

typedef struct qjsi_register_native_module_data {
    const qjsi_native_module_def_t *def;
} qjsi_register_native_module_data_t;

static qjsi_status_t qjsi_register_native_module_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_register_native_module_data_t *data = opaque;
    const qjsi_native_module_def_t *def = data->def;
    if (def == NULL || def->name == NULL || def->name[0] == '\0') {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }

    qjsi_native_module_entry_t *existing =
        qjsi_native_module_find(runtime, def->name);
    if (existing != NULL) {
        qjsi_native_module_entry_t **link = &runtime->native_modules;
        while (*link != NULL && *link != existing) {
            link = &(*link)->next;
        }
        if (*link == existing) {
            *link = existing->next;
        }
        qjsi_native_module_entry_free(runtime, existing);
    }

    qjsi_native_module_entry_t *entry = calloc(1, sizeof(*entry));
    if (entry == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    entry->name = strdup(def->name);
    if (entry->name == NULL) {
        free(entry);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    entry->populate = def->populate;
    entry->user_data = def->user_data;
    entry->finalize = def->finalize;
    entry->owns_finalize = true;
    entry->next = runtime->native_modules;
    runtime->native_modules = entry;
    return QJSI_OK;
}

qjsi_status_t qjsi_runtime_register_native_module(
    qjsi_runtime_t *runtime,
    const qjsi_native_module_def_t *def) {
    if (runtime == NULL || def == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_register_native_module_data_t data = {.def = def};
    return qjsi_internal_dispatch(
        runtime, qjsi_register_native_module_task, &data);
}

typedef struct qjsi_load_native_module_data {
    const char *name;
    qjsi_value_t **out_exports;
} qjsi_load_native_module_data_t;

static qjsi_status_t qjsi_runtime_load_native_module_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_load_native_module_data_t *data = opaque;
    if (data->name == NULL || data->name[0] == '\0') {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_native_module_entry_t *entry =
        qjsi_native_module_find(runtime, data->name);
    if (entry == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    JSValue exports = JS_UNDEFINED;
    qjsi_status_t status = qjsi_native_module_activate(runtime, entry, &exports);
    if (status != QJSI_OK) {
        return status;
    }
    if (data->out_exports == NULL) {
        JS_FreeValue(runtime->context, exports);
        return QJSI_OK;
    }
    *data->out_exports = qjsi_internal_wrap(runtime, exports);
    if (*data->out_exports == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    return QJSI_OK;
}

qjsi_status_t qjsi_runtime_load_native_module(
    qjsi_runtime_t *runtime,
    const char *name,
    qjsi_value_t **out_exports) {
    if (runtime == NULL || name == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    if (out_exports != NULL) {
        *out_exports = NULL;
    }
    qjsi_load_native_module_data_t data = {
        .name = name,
        .out_exports = out_exports,
    };
    return qjsi_internal_dispatch(
        runtime, qjsi_runtime_load_native_module_task, &data);
}
