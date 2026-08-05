#include <jni.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "qjsi/qjsi.h"

typedef struct qjsi_java_host_function {
    JavaVM *vm;
    jobject callback;
    jmethodID invoke;
} qjsi_java_host_function_t;

typedef struct qjsi_java_async_function {
    JavaVM *vm;
    jobject callback;
    jmethodID invoke;
} qjsi_java_async_function_t;

typedef struct qjsi_java_event_listener {
    JavaVM *vm;
    jobject callback;
    jmethodID on_event;
} qjsi_java_event_listener_t;

typedef struct qjsi_java_async_result {
    JavaVM *vm;
    jobject callback;
    jmethodID on_result;
} qjsi_java_async_result_t;

typedef struct qjsi_java_runtime {
    qjsi_runtime_t *runtime;
    JavaVM *vm;
    jobject instance;
    jmethodID schedule_pump;
    jmethodID resolve_worker_script;
} qjsi_java_runtime_t;

static void qjsi_throw(JNIEnv *env, qjsi_runtime_t *runtime, qjsi_status_t status) {
    jclass exception_class = (*env)->FindClass(
        env, "com/an3park/qjsi/QJSIException");
    if (exception_class == NULL) {
        return;
    }
    const char *message = runtime == NULL ? NULL : qjsi_last_exception(runtime);
    if (message == NULL) {
        message = qjsi_status_string(status);
    }
    (*env)->ThrowNew(env, exception_class, message);
    (*env)->DeleteLocalRef(env, exception_class);
}

static JNIEnv *qjsi_get_env(JavaVM *vm, bool *attached) {
    JNIEnv *env = NULL;
    *attached = false;
    jint status = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
#if defined(__ANDROID__)
        if ((*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK) {
#else
        if ((*vm)->AttachCurrentThread(vm, (void **)&env, NULL) != JNI_OK) {
#endif
            return NULL;
        }
        *attached = true;
    } else if (status != JNI_OK) {
        return NULL;
    }
    return env;
}

static qjsi_runtime_t *qjsi_runtime_from_handle(jlong handle) {
    qjsi_java_runtime_t *wrapper = (qjsi_java_runtime_t *)(intptr_t)handle;
    return wrapper == NULL ? NULL : wrapper->runtime;
}

static void qjsi_java_wake(
    qjsi_runtime_t *runtime, int64_t delay_ms, void *user_data) {
    (void)runtime;
    qjsi_java_runtime_t *wrapper = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(wrapper->vm, &attached);
    if (env != NULL) {
        (*env)->CallVoidMethod(
            env, wrapper->instance, wrapper->schedule_pump, (jlong)delay_ms);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
        }
    }
    if (attached) {
        (*wrapper->vm)->DetachCurrentThread(wrapper->vm);
    }
}

static void qjsi_java_resolve_worker(
    qjsi_runtime_t *runtime,
    const char *specifier,
    qjsi_worker_script_request_t *request,
    void *user_data) {
    (void)runtime;
    qjsi_java_runtime_t *wrapper = user_data;
    if (request == NULL) {
        return;
    }
    bool attached = false;
    JNIEnv *env = qjsi_get_env(wrapper->vm, &attached);
    if (env == NULL) {
        qjsi_worker_script_request_reject(request, "JNI environment unavailable");
        return;
    }
    jstring name = (*env)->NewStringUTF(env, specifier == NULL ? "" : specifier);
    if (name == NULL) {
        qjsi_worker_script_request_reject(request, "out of memory");
        if (attached) {
            (*wrapper->vm)->DetachCurrentThread(wrapper->vm);
        }
        return;
    }
    (*env)->CallVoidMethod(
        env,
        wrapper->instance,
        wrapper->resolve_worker_script,
        name,
        (jlong)(uintptr_t)request);
    (*env)->DeleteLocalRef(env, name);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        qjsi_worker_script_request_reject(request, "Worker script resolver failed");
    }
    if (attached) {
        (*wrapper->vm)->DetachCurrentThread(wrapper->vm);
    }
}

static jstring qjsi_arg_to_jstring(
    JNIEnv *env, size_t argc, qjsi_value_t *const *argv) {
    if (argc == 0 || argv == NULL || argv[0] == NULL) {
        return NULL;
    }
    char *utf8 = NULL;
    if (qjsi_to_string(argv[0], &utf8, NULL) != QJSI_OK) {
        return NULL;
    }
    jstring argument = (*env)->NewStringUTF(env, utf8);
    qjsi_string_free(utf8);
    return argument;
}

static qjsi_value_t *qjsi_java_host_callback(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    qjsi_java_host_function_t *host = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(host->vm, &attached);
    if (env == NULL) {
        return NULL;
    }

    jstring argument = qjsi_arg_to_jstring(env, argc, argv);
    jstring returned = (jstring)(*env)->CallObjectMethod(
        env, host->callback, host->invoke, argument);
    if (argument != NULL) {
        (*env)->DeleteLocalRef(env, argument);
    }

    qjsi_value_t *result = NULL;
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
    } else if (returned != NULL) {
        const char *characters = (*env)->GetStringUTFChars(env, returned, NULL);
        if (characters != NULL) {
            qjsi_new_string(runtime, characters, &result);
            (*env)->ReleaseStringUTFChars(env, returned, characters);
        }
        (*env)->DeleteLocalRef(env, returned);
    }
    if (attached) {
        (*host->vm)->DetachCurrentThread(host->vm);
    }
    return result;
}

static void qjsi_java_host_finalize(void *user_data) {
    qjsi_java_host_function_t *host = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(host->vm, &attached);
    if (env != NULL) {
        (*env)->DeleteGlobalRef(env, host->callback);
    }
    if (attached) {
        (*host->vm)->DetachCurrentThread(host->vm);
    }
    free(host);
}

static void qjsi_java_async_finalize(void *user_data) {
    qjsi_java_async_function_t *host = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(host->vm, &attached);
    if (env != NULL) {
        (*env)->DeleteGlobalRef(env, host->callback);
    }
    if (attached) {
        (*host->vm)->DetachCurrentThread(host->vm);
    }
    free(host);
}

static void qjsi_java_event_finalize(void *user_data) {
    qjsi_java_event_listener_t *host = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(host->vm, &attached);
    if (env != NULL) {
        (*env)->DeleteGlobalRef(env, host->callback);
    }
    if (attached) {
        (*host->vm)->DetachCurrentThread(host->vm);
    }
    free(host);
}

static qjsi_java_host_function_t *qjsi_java_host_retain(
    JNIEnv *env, jobject callback, const char *invoke_sig) {
    qjsi_java_host_function_t *host = calloc(1, sizeof(*host));
    if (host == NULL) {
        return NULL;
    }
    if ((*env)->GetJavaVM(env, &host->vm) != JNI_OK) {
        free(host);
        return NULL;
    }
    host->callback = (*env)->NewGlobalRef(env, callback);
    jclass callback_class = (*env)->GetObjectClass(env, callback);
    host->invoke = (*env)->GetMethodID(env, callback_class, "invoke", invoke_sig);
    (*env)->DeleteLocalRef(env, callback_class);
    if (host->callback == NULL || host->invoke == NULL) {
        if (host->callback != NULL) {
            (*env)->DeleteGlobalRef(env, host->callback);
        }
        free(host);
        return NULL;
    }
    return host;
}

typedef struct qjsi_java_deferred_proxy {
    qjsi_runtime_t *runtime;
    _Atomic(qjsi_native_deferred_t *) deferred;
} qjsi_java_deferred_proxy_t;

static void qjsi_java_async_fn(
    qjsi_runtime_t *runtime,
    qjsi_native_module_t *module,
    size_t argc,
    qjsi_value_t *const *argv,
    qjsi_native_deferred_t *deferred,
    void *user_data) {
    (void)module;
    qjsi_java_async_function_t *host = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(host->vm, &attached);
    if (env == NULL) {
        qjsi_native_deferred_reject(deferred, "JNI environment unavailable");
        return;
    }

    qjsi_java_deferred_proxy_t *proxy = calloc(1, sizeof(*proxy));
    if (proxy == NULL) {
        qjsi_native_deferred_reject(deferred, "out of memory");
        if (attached) {
            (*host->vm)->DetachCurrentThread(host->vm);
        }
        return;
    }
    proxy->runtime = runtime;
    atomic_store(&proxy->deferred, deferred);

    jclass module_class = (*env)->FindClass(env, "com/an3park/qjsi/QJSINativeModule");
    if (module_class == NULL) {
        free(proxy);
        qjsi_native_deferred_reject(deferred, "QJSINativeModule class missing");
        if (attached) {
            (*host->vm)->DetachCurrentThread(host->vm);
        }
        return;
    }
    jmethodID resolve_proxy = (*env)->GetStaticMethodID(
        env,
        module_class,
        "nativeDeferredResolveProxy",
        "(J)Lkotlin/jvm/functions/Function1;");
    jmethodID reject_proxy = (*env)->GetStaticMethodID(
        env,
        module_class,
        "nativeDeferredRejectProxy",
        "(J)Lkotlin/jvm/functions/Function1;");
    if (resolve_proxy == NULL || reject_proxy == NULL) {
        free(proxy);
        qjsi_native_deferred_reject(deferred, "deferred proxy methods missing");
        (*env)->DeleteLocalRef(env, module_class);
        if (attached) {
            (*host->vm)->DetachCurrentThread(host->vm);
        }
        return;
    }

    jstring argument = qjsi_arg_to_jstring(env, argc, argv);
    jobject resolve = (*env)->CallStaticObjectMethod(
        env, module_class, resolve_proxy, (jlong)(uintptr_t)proxy);
    jobject reject = (*env)->CallStaticObjectMethod(
        env, module_class, reject_proxy, (jlong)(uintptr_t)proxy);
    (*env)->DeleteLocalRef(env, module_class);
    if (resolve == NULL || reject == NULL || (*env)->ExceptionCheck(env)) {
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
        }
        free(proxy);
        qjsi_native_deferred_reject(deferred, "failed to build deferred proxies");
        if (argument != NULL) {
            (*env)->DeleteLocalRef(env, argument);
        }
        if (attached) {
            (*host->vm)->DetachCurrentThread(host->vm);
        }
        return;
    }

    (*env)->CallVoidMethod(
        env, host->callback, host->invoke, argument, resolve, reject);
    if (argument != NULL) {
        (*env)->DeleteLocalRef(env, argument);
    }
    (*env)->DeleteLocalRef(env, resolve);
    (*env)->DeleteLocalRef(env, reject);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
        qjsi_native_deferred_t *pending = atomic_exchange(&proxy->deferred, NULL);
        free(proxy);
        if (pending != NULL) {
            qjsi_native_deferred_reject(pending, "async host function failed");
        }
    }
    if (attached) {
        (*host->vm)->DetachCurrentThread(host->vm);
    }
}

static void qjsi_java_event_fn(
    qjsi_runtime_t *runtime,
    qjsi_native_module_t *module,
    const char *event,
    qjsi_value_t *payload,
    void *user_data) {
    (void)runtime;
    (void)module;
    (void)event;
    qjsi_java_event_listener_t *host = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(host->vm, &attached);
    if (env == NULL) {
        return;
    }
    jstring argument = NULL;
    if (payload != NULL) {
        char *utf8 = NULL;
        if (qjsi_to_string(payload, &utf8, NULL) == QJSI_OK) {
            argument = (*env)->NewStringUTF(env, utf8);
            qjsi_string_free(utf8);
        }
    }
    (*env)->CallVoidMethod(env, host->callback, host->on_event, argument);
    if (argument != NULL) {
        (*env)->DeleteLocalRef(env, argument);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
    }
    if (attached) {
        (*host->vm)->DetachCurrentThread(host->vm);
    }
}

static void qjsi_java_async_result_fn(
    qjsi_runtime_t *runtime,
    qjsi_native_module_t *module,
    qjsi_value_t *value,
    const char *error,
    void *user_data) {
    (void)runtime;
    (void)module;
    qjsi_java_async_result_t *host = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(host->vm, &attached);
    if (env == NULL) {
        qjsi_value_release(value);
        return;
    }
    jstring value_string = NULL;
    jstring error_string = NULL;
    if (error != NULL) {
        error_string = (*env)->NewStringUTF(env, error);
    } else if (value != NULL) {
        char *utf8 = NULL;
        if (qjsi_to_string(value, &utf8, NULL) == QJSI_OK) {
            value_string = (*env)->NewStringUTF(env, utf8);
            qjsi_string_free(utf8);
        }
    }
    qjsi_value_release(value);
    (*env)->CallVoidMethod(
        env, host->callback, host->on_result, value_string, error_string);
    if (value_string != NULL) {
        (*env)->DeleteLocalRef(env, value_string);
    }
    if (error_string != NULL) {
        (*env)->DeleteLocalRef(env, error_string);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
    }
    (*env)->DeleteGlobalRef(env, host->callback);
    if (attached) {
        (*host->vm)->DetachCurrentThread(host->vm);
    }
    free(host);
}

JNIEXPORT jlong JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeCreate(JNIEnv *env, jobject instance) {
    qjsi_java_runtime_t *wrapper = calloc(1, sizeof(*wrapper));
    if (wrapper == NULL) {
        qjsi_throw(env, NULL, QJSI_ERROR_OUT_OF_MEMORY);
        return 0;
    }
    if ((*env)->GetJavaVM(env, &wrapper->vm) != JNI_OK) {
        free(wrapper);
        qjsi_throw(env, NULL, QJSI_ERROR_RUNTIME_STOPPED);
        return 0;
    }
    wrapper->instance = (*env)->NewGlobalRef(env, instance);
    jclass runtime_class = (*env)->GetObjectClass(env, instance);
    wrapper->schedule_pump = (*env)->GetMethodID(
        env, runtime_class, "scheduleNativePump", "(J)V");
    wrapper->resolve_worker_script = (*env)->GetMethodID(
        env,
        runtime_class,
        "resolveWorkerScript",
        "(Ljava/lang/String;J)V");
    (*env)->DeleteLocalRef(env, runtime_class);
    if (wrapper->instance == NULL || wrapper->schedule_pump == NULL ||
        wrapper->resolve_worker_script == NULL) {
        if (wrapper->instance != NULL) {
            (*env)->DeleteGlobalRef(env, wrapper->instance);
        }
        free(wrapper);
        return 0;
    }
    qjsi_runtime_config_t config = {
        .threading_mode = QJSI_THREADING_CURRENT,
        .on_wake = qjsi_java_wake,
        .resolve_worker_script = qjsi_java_resolve_worker,
        .user_data = wrapper,
    };
    qjsi_status_t status = qjsi_runtime_create(&config, &wrapper->runtime);
    if (status != QJSI_OK) {
        (*env)->DeleteGlobalRef(env, wrapper->instance);
        free(wrapper);
        qjsi_throw(env, NULL, status);
        return 0;
    }
    status = qjsi_native_modules_install(wrapper->runtime);
    if (status != QJSI_OK) {
        qjsi_runtime_destroy(wrapper->runtime);
        (*env)->DeleteGlobalRef(env, wrapper->instance);
        free(wrapper);
        qjsi_throw(env, NULL, status);
        return 0;
    }
    return (jlong)(intptr_t)wrapper;
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeDestroy(
    JNIEnv *env, jobject instance, jlong handle) {
    (void)instance;
    qjsi_java_runtime_t *wrapper = (qjsi_java_runtime_t *)(intptr_t)handle;
    if (wrapper != NULL) {
        qjsi_runtime_destroy(wrapper->runtime);
        (*env)->DeleteGlobalRef(env, wrapper->instance);
        free(wrapper);
    }
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativePump(
    JNIEnv *env, jobject instance, jlong handle) {
    (void)instance;
    qjsi_java_runtime_t *wrapper = (qjsi_java_runtime_t *)(intptr_t)handle;
    qjsi_status_t status = wrapper == NULL
        ? QJSI_ERROR_INVALID_ARGUMENT
        : qjsi_runtime_pump(wrapper->runtime);
    if (status != QJSI_OK && status != QJSI_ERROR_RUNTIME_STOPPED) {
        qjsi_throw(env, wrapper == NULL ? NULL : wrapper->runtime, status);
    }
}

JNIEXPORT jstring JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeEvaluate(
    JNIEnv *env, jobject instance, jlong handle, jstring source, jstring filename) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(handle);
    if (runtime == NULL || source == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return NULL;
    }
    const char *source_utf8 = (*env)->GetStringUTFChars(env, source, NULL);
    const char *filename_utf8 = filename == NULL
        ? "<kotlin>" : (*env)->GetStringUTFChars(env, filename, NULL);
    if (source_utf8 == NULL || filename_utf8 == NULL) {
        if (source_utf8 != NULL) {
            (*env)->ReleaseStringUTFChars(env, source, source_utf8);
        }
        return NULL;
    }

    qjsi_value_t *value = NULL;
    qjsi_status_t status = qjsi_eval(
        runtime, source_utf8, filename_utf8, &value);
    (*env)->ReleaseStringUTFChars(env, source, source_utf8);
    if (filename != NULL) {
        (*env)->ReleaseStringUTFChars(env, filename, filename_utf8);
    }
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
        return NULL;
    }

    char *result_utf8 = NULL;
    status = qjsi_to_string(value, &result_utf8, NULL);
    qjsi_value_release(value);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
        return NULL;
    }
    jstring result = (*env)->NewStringUTF(env, result_utf8);
    qjsi_string_free(result_utf8);
    return result;
}

JNIEXPORT jlong JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeCreateModule(
    JNIEnv *env, jobject instance, jlong handle, jstring name) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(handle);
    if (runtime == NULL || name == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return 0;
    }
    const char *name_utf8 = (*env)->GetStringUTFChars(env, name, NULL);
    if (name_utf8 == NULL) {
        return 0;
    }
    qjsi_native_module_t *module = NULL;
    qjsi_status_t status = qjsi_native_module_create(runtime, name_utf8, &module);
    (*env)->ReleaseStringUTFChars(env, name, name_utf8);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
        return 0;
    }
    return (jlong)(uintptr_t)module;
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeExportValue(
    JNIEnv *env,
    jobject instance,
    jlong runtime_handle,
    jlong module_handle,
    jstring name,
    jstring value) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(runtime_handle);
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (runtime == NULL || module == NULL || name == NULL || value == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }
    const char *name_utf8 = (*env)->GetStringUTFChars(env, name, NULL);
    const char *value_utf8 = (*env)->GetStringUTFChars(env, value, NULL);
    if (name_utf8 == NULL || value_utf8 == NULL) {
        if (name_utf8 != NULL) {
            (*env)->ReleaseStringUTFChars(env, name, name_utf8);
        }
        return;
    }
    qjsi_value_t *qjsi_value = NULL;
    qjsi_status_t status = qjsi_new_string(runtime, value_utf8, &qjsi_value);
    (*env)->ReleaseStringUTFChars(env, value, value_utf8);
    if (status != QJSI_OK) {
        (*env)->ReleaseStringUTFChars(env, name, name_utf8);
        qjsi_throw(env, runtime, status);
        return;
    }
    status = qjsi_native_module_export_value(module, name_utf8, qjsi_value);
    (*env)->ReleaseStringUTFChars(env, name, name_utf8);
    qjsi_value_release(qjsi_value);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
    }
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeExportFunction(
    JNIEnv *env,
    jobject instance,
    jlong runtime_handle,
    jlong module_handle,
    jstring name,
    jobject callback) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(runtime_handle);
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (runtime == NULL || module == NULL || name == NULL || callback == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }
    qjsi_java_host_function_t *host = qjsi_java_host_retain(
        env, callback, "(Ljava/lang/String;)Ljava/lang/String;");
    if (host == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_OUT_OF_MEMORY);
        return;
    }
    const char *name_utf8 = (*env)->GetStringUTFChars(env, name, NULL);
    if (name_utf8 == NULL) {
        qjsi_java_host_finalize(host);
        return;
    }
    qjsi_status_t status = qjsi_native_module_export_function(
        module,
        name_utf8,
        1,
        qjsi_java_host_callback,
        host,
        qjsi_java_host_finalize);
    (*env)->ReleaseStringUTFChars(env, name, name_utf8);
    if (status != QJSI_OK) {
        qjsi_java_host_finalize(host);
        qjsi_throw(env, runtime, status);
    }
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeExportAsync(
    JNIEnv *env,
    jobject instance,
    jlong runtime_handle,
    jlong module_handle,
    jstring name,
    jobject callback) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(runtime_handle);
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (runtime == NULL || module == NULL || name == NULL || callback == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }
    qjsi_java_async_function_t *host = calloc(1, sizeof(*host));
    if (host == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_OUT_OF_MEMORY);
        return;
    }
    if ((*env)->GetJavaVM(env, &host->vm) != JNI_OK) {
        free(host);
        qjsi_throw(env, runtime, QJSI_ERROR_RUNTIME_STOPPED);
        return;
    }
    host->callback = (*env)->NewGlobalRef(env, callback);
    jclass callback_class = (*env)->GetObjectClass(env, callback);
    host->invoke = (*env)->GetMethodID(
        env,
        callback_class,
        "invoke",
        "(Ljava/lang/String;Lkotlin/jvm/functions/Function1;Lkotlin/jvm/functions/Function1;)V");
    (*env)->DeleteLocalRef(env, callback_class);
    if (host->callback == NULL || host->invoke == NULL) {
        if (host->callback != NULL) {
            (*env)->DeleteGlobalRef(env, host->callback);
        }
        free(host);
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }
    const char *name_utf8 = (*env)->GetStringUTFChars(env, name, NULL);
    if (name_utf8 == NULL) {
        qjsi_java_async_finalize(host);
        return;
    }
    qjsi_status_t status = qjsi_native_module_export_async(
        module,
        name_utf8,
        1,
        qjsi_java_async_fn,
        host,
        qjsi_java_async_finalize);
    (*env)->ReleaseStringUTFChars(env, name, name_utf8);
    if (status != QJSI_OK) {
        qjsi_java_async_finalize(host);
        qjsi_throw(env, runtime, status);
    }
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeOn(
    JNIEnv *env,
    jobject instance,
    jlong runtime_handle,
    jlong module_handle,
    jstring event,
    jobject listener) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(runtime_handle);
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (runtime == NULL || module == NULL || event == NULL || listener == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }
    qjsi_java_event_listener_t *host = calloc(1, sizeof(*host));
    if (host == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_OUT_OF_MEMORY);
        return;
    }
    if ((*env)->GetJavaVM(env, &host->vm) != JNI_OK) {
        free(host);
        qjsi_throw(env, runtime, QJSI_ERROR_RUNTIME_STOPPED);
        return;
    }
    host->callback = (*env)->NewGlobalRef(env, listener);
    jclass callback_class = (*env)->GetObjectClass(env, listener);
    host->on_event = (*env)->GetMethodID(
        env, callback_class, "onEvent", "(Ljava/lang/String;)V");
    (*env)->DeleteLocalRef(env, callback_class);
    if (host->callback == NULL || host->on_event == NULL) {
        if (host->callback != NULL) {
            (*env)->DeleteGlobalRef(env, host->callback);
        }
        free(host);
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }
    const char *event_utf8 = (*env)->GetStringUTFChars(env, event, NULL);
    if (event_utf8 == NULL) {
        qjsi_java_event_finalize(host);
        return;
    }
    qjsi_status_t status = qjsi_native_module_on(
        module, event_utf8, qjsi_java_event_fn, host, qjsi_java_event_finalize);
    (*env)->ReleaseStringUTFChars(env, event, event_utf8);
    if (status != QJSI_OK) {
        qjsi_java_event_finalize(host);
        qjsi_throw(env, runtime, status);
    }
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeEmit(
    JNIEnv *env,
    jobject instance,
    jlong runtime_handle,
    jlong module_handle,
    jstring event,
    jstring payload) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(runtime_handle);
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (runtime == NULL || module == NULL || event == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }
    const char *event_utf8 = (*env)->GetStringUTFChars(env, event, NULL);
    if (event_utf8 == NULL) {
        return;
    }
    qjsi_value_t *value = NULL;
    qjsi_status_t status = QJSI_OK;
    if (payload != NULL) {
        const char *payload_utf8 = (*env)->GetStringUTFChars(env, payload, NULL);
        if (payload_utf8 == NULL) {
            (*env)->ReleaseStringUTFChars(env, event, event_utf8);
            return;
        }
        status = qjsi_new_string(runtime, payload_utf8, &value);
        (*env)->ReleaseStringUTFChars(env, payload, payload_utf8);
        if (status != QJSI_OK) {
            (*env)->ReleaseStringUTFChars(env, event, event_utf8);
            qjsi_throw(env, runtime, status);
            return;
        }
    }
    status = qjsi_native_module_emit(module, event_utf8, value);
    (*env)->ReleaseStringUTFChars(env, event, event_utf8);
    qjsi_value_release(value);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
    }
}

JNIEXPORT jstring JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeCall(
    JNIEnv *env,
    jobject instance,
    jlong runtime_handle,
    jlong module_handle,
    jstring name,
    jstring argument) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(runtime_handle);
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (runtime == NULL || module == NULL || name == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return NULL;
    }
    const char *name_utf8 = (*env)->GetStringUTFChars(env, name, NULL);
    if (name_utf8 == NULL) {
        return NULL;
    }
    qjsi_value_t *arg_value = NULL;
    qjsi_value_t *argv_storage[1];
    qjsi_value_t *const *argv = NULL;
    size_t argc = 0;
    qjsi_status_t status = QJSI_OK;
    if (argument != NULL) {
        const char *argument_utf8 = (*env)->GetStringUTFChars(env, argument, NULL);
        if (argument_utf8 == NULL) {
            (*env)->ReleaseStringUTFChars(env, name, name_utf8);
            return NULL;
        }
        status = qjsi_new_string(runtime, argument_utf8, &arg_value);
        (*env)->ReleaseStringUTFChars(env, argument, argument_utf8);
        if (status != QJSI_OK) {
            (*env)->ReleaseStringUTFChars(env, name, name_utf8);
            qjsi_throw(env, runtime, status);
            return NULL;
        }
        argv_storage[0] = arg_value;
        argv = argv_storage;
        argc = 1;
    }
    qjsi_value_t *result = NULL;
    status = qjsi_native_module_call(module, name_utf8, argc, argv, &result);
    (*env)->ReleaseStringUTFChars(env, name, name_utf8);
    qjsi_value_release(arg_value);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
        return NULL;
    }
    if (result == NULL) {
        return NULL;
    }
    char *result_utf8 = NULL;
    status = qjsi_to_string(result, &result_utf8, NULL);
    qjsi_value_release(result);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
        return NULL;
    }
    jstring output = (*env)->NewStringUTF(env, result_utf8);
    qjsi_string_free(result_utf8);
    return output;
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeCallAsync(
    JNIEnv *env,
    jobject instance,
    jlong runtime_handle,
    jlong module_handle,
    jstring name,
    jstring argument,
    jobject callback) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(runtime_handle);
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (runtime == NULL || module == NULL || name == NULL || callback == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }
    qjsi_java_async_result_t *host = calloc(1, sizeof(*host));
    if (host == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_OUT_OF_MEMORY);
        return;
    }
    if ((*env)->GetJavaVM(env, &host->vm) != JNI_OK) {
        free(host);
        qjsi_throw(env, runtime, QJSI_ERROR_RUNTIME_STOPPED);
        return;
    }
    host->callback = (*env)->NewGlobalRef(env, callback);
    jclass callback_class = (*env)->GetObjectClass(env, callback);
    host->on_result = (*env)->GetMethodID(
        env,
        callback_class,
        "onResult",
        "(Ljava/lang/String;Ljava/lang/String;)V");
    (*env)->DeleteLocalRef(env, callback_class);
    if (host->callback == NULL || host->on_result == NULL) {
        if (host->callback != NULL) {
            (*env)->DeleteGlobalRef(env, host->callback);
        }
        free(host);
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }

    const char *name_utf8 = (*env)->GetStringUTFChars(env, name, NULL);
    if (name_utf8 == NULL) {
        (*env)->DeleteGlobalRef(env, host->callback);
        free(host);
        return;
    }
    qjsi_value_t *arg_value = NULL;
    qjsi_value_t *argv_storage[1];
    qjsi_value_t *const *argv = NULL;
    size_t argc = 0;
    qjsi_status_t status = QJSI_OK;
    if (argument != NULL) {
        const char *argument_utf8 = (*env)->GetStringUTFChars(env, argument, NULL);
        if (argument_utf8 == NULL) {
            (*env)->ReleaseStringUTFChars(env, name, name_utf8);
            (*env)->DeleteGlobalRef(env, host->callback);
            free(host);
            return;
        }
        status = qjsi_new_string(runtime, argument_utf8, &arg_value);
        (*env)->ReleaseStringUTFChars(env, argument, argument_utf8);
        if (status != QJSI_OK) {
            (*env)->ReleaseStringUTFChars(env, name, name_utf8);
            (*env)->DeleteGlobalRef(env, host->callback);
            free(host);
            qjsi_throw(env, runtime, status);
            return;
        }
        argv_storage[0] = arg_value;
        argv = argv_storage;
        argc = 1;
    }
    status = qjsi_native_module_call_async(
        module,
        name_utf8,
        argc,
        argv,
        qjsi_java_async_result_fn,
        host);
    (*env)->ReleaseStringUTFChars(env, name, name_utf8);
    qjsi_value_release(arg_value);
    if (status != QJSI_OK) {
        (*env)->DeleteGlobalRef(env, host->callback);
        free(host);
        qjsi_throw(env, runtime, status);
    }
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeRelease(
    JNIEnv *env, jobject instance, jlong module_handle) {
    (void)env;
    (void)instance;
    qjsi_native_module_release((qjsi_native_module_t *)(uintptr_t)module_handle);
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeDeferredResolve(
    JNIEnv *env, jclass clazz, jlong proxy_handle, jstring value) {
    (void)clazz;
    qjsi_java_deferred_proxy_t *proxy =
        (qjsi_java_deferred_proxy_t *)(uintptr_t)proxy_handle;
    if (proxy == NULL) {
        return;
    }
    qjsi_native_deferred_t *deferred = atomic_exchange(&proxy->deferred, NULL);
    if (deferred == NULL) {
        return;
    }
    qjsi_runtime_t *runtime = proxy->runtime;
    free(proxy);
    if (value == NULL) {
        qjsi_native_deferred_resolve(deferred, NULL);
        return;
    }
    const char *utf8 = (*env)->GetStringUTFChars(env, value, NULL);
    if (utf8 == NULL) {
        qjsi_native_deferred_reject(deferred, "out of memory");
        return;
    }
    qjsi_value_t *qjsi_value = NULL;
    qjsi_status_t status = qjsi_new_string(runtime, utf8, &qjsi_value);
    (*env)->ReleaseStringUTFChars(env, value, utf8);
    if (status != QJSI_OK) {
        qjsi_native_deferred_reject(deferred, qjsi_status_string(status));
        return;
    }
    status = qjsi_native_deferred_resolve(deferred, qjsi_value);
    qjsi_value_release(qjsi_value);
    if (status != QJSI_OK) {
        qjsi_native_deferred_reject(deferred, qjsi_status_string(status));
    }
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeDeferredReject(
    JNIEnv *env, jclass clazz, jlong proxy_handle, jstring message) {
    (void)clazz;
    qjsi_java_deferred_proxy_t *proxy =
        (qjsi_java_deferred_proxy_t *)(uintptr_t)proxy_handle;
    if (proxy == NULL) {
        return;
    }
    qjsi_native_deferred_t *deferred = atomic_exchange(&proxy->deferred, NULL);
    if (deferred == NULL) {
        return;
    }
    free(proxy);
    const char *utf8 = "rejected";
    const char *owned = NULL;
    if (message != NULL) {
        owned = (*env)->GetStringUTFChars(env, message, NULL);
        if (owned != NULL) {
            utf8 = owned;
        }
    }
    qjsi_native_deferred_reject(deferred, utf8);
    if (owned != NULL) {
        (*env)->ReleaseStringUTFChars(env, message, owned);
    }
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeCompleteWorkerScript(
    JNIEnv *env,
    jobject instance,
    jlong request_handle,
    jstring source,
    jstring error_message) {
    (void)instance;
    qjsi_worker_script_request_t *request =
        (qjsi_worker_script_request_t *)(uintptr_t)request_handle;
    if (request == NULL) {
        return;
    }
    if (source != NULL) {
        const char *characters = (*env)->GetStringUTFChars(env, source, NULL);
        if (characters == NULL) {
            qjsi_worker_script_request_reject(request, "out of memory");
            return;
        }
        qjsi_worker_script_request_resolve(request, characters, 0);
        (*env)->ReleaseStringUTFChars(env, source, characters);
        return;
    }
    const char *message = "Worker script could not be resolved";
    const char *owned = NULL;
    if (error_message != NULL) {
        owned = (*env)->GetStringUTFChars(env, error_message, NULL);
        if (owned != NULL) {
            message = owned;
        }
    }
    qjsi_worker_script_request_reject(request, message);
    if (owned != NULL) {
        (*env)->ReleaseStringUTFChars(env, error_message, owned);
    }
}
