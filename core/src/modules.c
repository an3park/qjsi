#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void qjsi_internal_clear_module_loader(qjsi_runtime_t *runtime) {
    if (runtime == NULL || !runtime->has_module_loader) {
        return;
    }
    qjsi_host_object_finalize_fn finalize = runtime->module_loader.finalize;
    void *user_data = runtime->module_loader.user_data;
    memset(&runtime->module_loader, 0, sizeof(runtime->module_loader));
    runtime->has_module_loader = false;
    if (runtime->js_runtime != NULL) {
        JS_SetModuleLoaderFunc(runtime->js_runtime, NULL, NULL, NULL);
    }
    if (finalize != NULL) {
        finalize(user_data);
    }
}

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

        qjsi_internal_drain_jobs(runtime);
        qjsi_event_loop_fire_due(runtime);
        qjsi_internal_drain_jobs(runtime);

        state = JS_PromiseState(runtime->context, value);
        if (state != JS_PROMISE_PENDING) {
            continue;
        }
        if (JS_IsJobPending(runtime->js_runtime)) {
            continue;
        }

        int64_t deadline = qjsi_event_loop_next_deadline(runtime);
        if (deadline < 0) {
            JS_FreeValue(runtime->context, value);
            return JS_ThrowInternalError(
                runtime->context,
                "unresolved promise during synchronous module evaluation");
        }

        int64_t now = qjsi_monotonic_milliseconds();
        if (deadline > now) {
            int64_t remaining = deadline - now;
            struct timespec pause = {
                .tv_sec = (time_t)(remaining / 1000),
                .tv_nsec = (long)((remaining % 1000) * 1000000L),
            };
            nanosleep(&pause, NULL);
        }
    }
}

int qjsi_internal_set_import_meta(
    qjsi_runtime_t *runtime, JSValueConst module_value, bool is_main) {
    if (!JS_IsModule(module_value)) {
        JS_ThrowTypeError(runtime->context, "not a module");
        return -1;
    }

    JSModuleDef *module = JS_VALUE_GET_PTR(module_value);
    JSAtom module_name_atom = JS_GetModuleName(runtime->context, module);
    const char *module_name = JS_AtomToCString(runtime->context, module_name_atom);
    JS_FreeAtom(runtime->context, module_name_atom);
    if (module_name == NULL) {
        return -1;
    }

    char url_buffer[1024];
    const char *url = module_name;
    if (strchr(module_name, ':') == NULL) {
        int written = snprintf(
            url_buffer, sizeof(url_buffer), "file://%s", module_name);
        if (written < 0 || (size_t)written >= sizeof(url_buffer)) {
            JS_FreeCString(runtime->context, module_name);
            JS_ThrowInternalError(runtime->context, "module URL too long");
            return -1;
        }
        url = url_buffer;
    }

    JSValue meta = JS_GetImportMeta(runtime->context, module);
    if (JS_IsException(meta)) {
        JS_FreeCString(runtime->context, module_name);
        return -1;
    }
    JS_DefinePropertyValueStr(
        runtime->context,
        meta,
        "url",
        JS_NewString(runtime->context, url),
        JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(
        runtime->context,
        meta,
        "main",
        JS_NewBool(runtime->context, is_main),
        JS_PROP_C_W_E);
    JS_FreeValue(runtime->context, meta);
    JS_FreeCString(runtime->context, module_name);
    return 0;
}

static char *qjsi_module_normalize(
    JSContext *context,
    const char *base_name,
    const char *module_name,
    void *opaque) {
    qjsi_runtime_t *runtime = opaque;
    if (runtime == NULL || !runtime->has_module_loader ||
        runtime->module_loader.normalize == NULL) {
        return NULL;
    }

    char *normalized = NULL;
    qjsi_status_t status = runtime->module_loader.normalize(
        runtime,
        base_name,
        module_name,
        &normalized,
        runtime->module_loader.user_data);
    if (status != QJSI_OK || normalized == NULL) {
        free(normalized);
        if (!JS_HasException(context)) {
            if (status == QJSI_ERROR_OUT_OF_MEMORY) {
                JS_ThrowOutOfMemory(context);
            } else {
                JS_ThrowReferenceError(
                    context,
                    "could not normalize module '%s'",
                    module_name == NULL ? "" : module_name);
            }
        }
        return NULL;
    }

    char *copy = js_strdup(context, normalized);
    free(normalized);
    return copy;
}

static JSModuleDef *qjsi_module_load(
    JSContext *context, const char *module_name, void *opaque) {
    qjsi_runtime_t *runtime = opaque;
    if (runtime == NULL || !runtime->has_module_loader ||
        runtime->module_loader.load == NULL) {
        JS_ThrowReferenceError(
            context,
            "could not load module '%s'",
            module_name == NULL ? "" : module_name);
        return NULL;
    }

    char *source = NULL;
    size_t length = 0;
    qjsi_status_t status = runtime->module_loader.load(
        runtime,
        module_name,
        &source,
        &length,
        runtime->module_loader.user_data);
    if (status != QJSI_OK || source == NULL) {
        free(source);
        if (!JS_HasException(context)) {
            if (status == QJSI_ERROR_OUT_OF_MEMORY) {
                JS_ThrowOutOfMemory(context);
            } else {
                JS_ThrowReferenceError(
                    context,
                    "could not load module '%s'",
                    module_name == NULL ? "" : module_name);
            }
        }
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
    if (qjsi_internal_set_import_meta(runtime, compiled, false) < 0) {
        JS_FreeValue(context, compiled);
        return NULL;
    }

    JSModuleDef *module = JS_VALUE_GET_PTR(compiled);
    JS_FreeValue(context, compiled);
    return module;
}

typedef struct qjsi_module_loader_data {
    qjsi_module_loader_t loader;
    bool clear;
} qjsi_module_loader_data_t;

static qjsi_status_t qjsi_set_module_loader_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_module_loader_data_t *data = opaque;
    qjsi_internal_clear_module_loader(runtime);
    if (data->clear) {
        return QJSI_OK;
    }
    if (data->loader.load == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }

    runtime->module_loader = data->loader;
    runtime->has_module_loader = true;
    JS_SetModuleLoaderFunc(
        runtime->js_runtime,
        data->loader.normalize == NULL ? NULL : qjsi_module_normalize,
        qjsi_module_load,
        runtime);
    return QJSI_OK;
}

qjsi_status_t qjsi_runtime_set_module_loader(
    qjsi_runtime_t *runtime,
    const qjsi_module_loader_t *loader) {
    if (runtime == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    if (loader != NULL && loader->load == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    qjsi_module_loader_data_t data = {
        .clear = loader == NULL,
    };
    if (loader != NULL) {
        data.loader = *loader;
    }
    return qjsi_internal_dispatch(runtime, qjsi_set_module_loader_task, &data);
}

typedef struct qjsi_eval_module_data {
    const char *source;
    const char *filename;
    qjsi_value_t **result;
} qjsi_eval_module_data_t;

static qjsi_status_t qjsi_eval_module_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_eval_module_data_t *data = opaque;
    JSValue module_value = JS_Eval(
        runtime->context,
        data->source,
        strlen(data->source),
        data->filename,
        JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(module_value)) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    if (qjsi_internal_set_import_meta(runtime, module_value, true) < 0) {
        JS_FreeValue(runtime->context, module_value);
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }

    JSValue evaluation = JS_EvalFunction(
        runtime->context, JS_DupValue(runtime->context, module_value));
    evaluation = qjsi_internal_await(runtime, evaluation);
    if (JS_IsException(evaluation)) {
        JS_FreeValue(runtime->context, module_value);
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    JS_FreeValue(runtime->context, evaluation);

    JSModuleDef *module = JS_VALUE_GET_PTR(module_value);
    JSValue namespace = JS_GetModuleNamespace(runtime->context, module);
    JS_FreeValue(runtime->context, module_value);
    if (JS_IsException(namespace)) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }

    if (data->result != NULL) {
        *data->result = qjsi_internal_wrap(runtime, namespace);
        return *data->result == NULL ? QJSI_ERROR_OUT_OF_MEMORY : QJSI_OK;
    }
    JS_FreeValue(runtime->context, namespace);
    return QJSI_OK;
}

qjsi_status_t qjsi_eval_module(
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
    qjsi_eval_module_data_t data = {
        .source = source,
        .filename = filename == NULL ? "<module>" : filename,
        .result = out_value,
    };
    return qjsi_internal_dispatch(runtime, qjsi_eval_module_task, &data);
}

typedef struct qjsi_import_module_data {
    const char *module_name;
    qjsi_value_t **result;
} qjsi_import_module_data_t;

static qjsi_status_t qjsi_import_module_task(
    qjsi_runtime_t *runtime, void *opaque) {
    qjsi_import_module_data_t *data = opaque;
    if (!runtime->has_module_loader) {
        JS_ThrowReferenceError(
            runtime->context,
            "module loader is not installed");
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }

    JSValue promise = JS_LoadModule(runtime->context, "", data->module_name);
    if (JS_IsException(promise)) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    JSValue namespace = qjsi_internal_await(runtime, promise);
    if (JS_IsException(namespace)) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }

    if (data->result != NULL) {
        *data->result = qjsi_internal_wrap(runtime, namespace);
        return *data->result == NULL ? QJSI_ERROR_OUT_OF_MEMORY : QJSI_OK;
    }
    JS_FreeValue(runtime->context, namespace);
    return QJSI_OK;
}

qjsi_status_t qjsi_import_module(
    qjsi_runtime_t *runtime,
    const char *module_name,
    qjsi_value_t **out_value) {
    if (runtime == NULL || module_name == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    if (out_value != NULL) {
        *out_value = NULL;
    }
    qjsi_import_module_data_t data = {
        .module_name = module_name,
        .result = out_value,
    };
    return qjsi_internal_dispatch(runtime, qjsi_import_module_task, &data);
}
