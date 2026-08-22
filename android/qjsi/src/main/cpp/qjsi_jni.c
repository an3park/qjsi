#include <jni.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "qjsi/qjsi.h"

typedef struct qjsi_java_runtime {
    qjsi_runtime_t *runtime;
    JavaVM *vm;
    jobject instance;
    jmethodID schedule_pump;
    jmethodID resolve_worker_script;
    jmethodID wrap_values;
    jmethodID wrap_value;
} qjsi_java_runtime_t;

typedef struct qjsi_java_host_function {
    JavaVM *vm;
    qjsi_java_runtime_t *wrapper;
    jobject callback;
    jmethodID invoke;
} qjsi_java_host_function_t;

typedef struct qjsi_java_async_function {
    JavaVM *vm;
    qjsi_java_runtime_t *wrapper;
    jobject callback;
    jmethodID invoke;
} qjsi_java_async_function_t;

typedef struct qjsi_java_event_listener {
    JavaVM *vm;
    qjsi_java_runtime_t *wrapper;
    jobject callback;
    jmethodID on_event;
} qjsi_java_event_listener_t;

typedef struct qjsi_java_async_result {
    JavaVM *vm;
    qjsi_java_runtime_t *wrapper;
    jobject callback;
    jmethodID on_result;
} qjsi_java_async_result_t;

typedef struct qjsi_java_deferred_proxy {
    qjsi_runtime_t *runtime;
    _Atomic(qjsi_native_deferred_t *) deferred;
} qjsi_java_deferred_proxy_t;

typedef struct qjsi_jni_cache {
    jclass exception_class;
    jclass module_class;
    jclass value_class;
    jmethodID value_take_handle;
    jmethodID deferred_resolve_proxy;
    jmethodID deferred_reject_proxy;
} qjsi_jni_cache_t;

static qjsi_jni_cache_t g_cache;

static jclass qjsi_global_class(JNIEnv *env, const char *name) {
    jclass local = (*env)->FindClass(env, name);
    if (local == NULL) {
        return NULL;
    }
    jclass global = (*env)->NewGlobalRef(env, local);
    (*env)->DeleteLocalRef(env, local);
    return global;
}

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)reserved;
    JNIEnv *env = NULL;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) {
        return JNI_ERR;
    }

    g_cache.exception_class = qjsi_global_class(env, "com/an3park/qjsi/QJSIException");
    g_cache.module_class = qjsi_global_class(env, "com/an3park/qjsi/QJSINativeModule");
    g_cache.value_class = qjsi_global_class(env, "com/an3park/qjsi/QJSIValue");
    if (g_cache.exception_class == NULL || g_cache.module_class == NULL ||
        g_cache.value_class == NULL) {
        return JNI_ERR;
    }

    g_cache.value_take_handle = (*env)->GetMethodID(
        env, g_cache.value_class, "takeHandle", "()J");
    g_cache.deferred_resolve_proxy = (*env)->GetStaticMethodID(
        env,
        g_cache.module_class,
        "nativeDeferredResolveProxy",
        "(J)Lkotlin/jvm/functions/Function1;");
    g_cache.deferred_reject_proxy = (*env)->GetStaticMethodID(
        env,
        g_cache.module_class,
        "nativeDeferredRejectProxy",
        "(J)Lkotlin/jvm/functions/Function1;");
    if (g_cache.value_take_handle == NULL ||
        g_cache.deferred_resolve_proxy == NULL ||
        g_cache.deferred_reject_proxy == NULL) {
        return JNI_ERR;
    }
    return JNI_VERSION_1_6;
}

JNIEXPORT void JNICALL JNI_OnUnload(JavaVM *vm, void *reserved) {
    (void)reserved;
    JNIEnv *env = NULL;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) {
        return;
    }
    if (g_cache.exception_class != NULL) {
        (*env)->DeleteGlobalRef(env, g_cache.exception_class);
    }
    if (g_cache.module_class != NULL) {
        (*env)->DeleteGlobalRef(env, g_cache.module_class);
    }
    if (g_cache.value_class != NULL) {
        (*env)->DeleteGlobalRef(env, g_cache.value_class);
    }
    memset(&g_cache, 0, sizeof(g_cache));
}

static void qjsi_throw(JNIEnv *env, qjsi_runtime_t *runtime, qjsi_status_t status) {
    if (g_cache.exception_class == NULL) {
        return;
    }
    const char *message = runtime == NULL ? NULL : qjsi_last_exception(runtime);
    if (message == NULL) {
        message = qjsi_status_string(status);
    }
    (*env)->ThrowNew(env, g_cache.exception_class, message);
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

static qjsi_java_runtime_t *qjsi_wrapper_from_handle(jlong handle) {
    return (qjsi_java_runtime_t *)(intptr_t)handle;
}

static qjsi_runtime_t *qjsi_runtime_from_handle(jlong handle) {
    qjsi_java_runtime_t *wrapper = qjsi_wrapper_from_handle(handle);
    return wrapper == NULL ? NULL : wrapper->runtime;
}

static qjsi_value_t *qjsi_value_from_handle(jlong handle) {
    return (qjsi_value_t *)(uintptr_t)handle;
}

static jlong qjsi_value_to_handle(qjsi_value_t *value) {
    return (jlong)(uintptr_t)value;
}

static jstring qjsi_new_jstring_utf8(
    JNIEnv *env, const char *utf8, size_t length) {
    if (utf8 == NULL) {
        return NULL;
    }
    jbyteArray bytes = (*env)->NewByteArray(env, (jsize)length);
    if (bytes == NULL) {
        return NULL;
    }
    (*env)->SetByteArrayRegion(env, bytes, 0, (jsize)length, (const jbyte *)utf8);
    jclass string_class = (*env)->FindClass(env, "java/lang/String");
    if (string_class == NULL) {
        (*env)->DeleteLocalRef(env, bytes);
        return NULL;
    }
    jmethodID ctor = (*env)->GetMethodID(env, string_class, "<init>", "([BLjava/lang/String;)V");
    jstring charset = (*env)->NewStringUTF(env, "UTF-8");
    if (ctor == NULL || charset == NULL) {
        (*env)->DeleteLocalRef(env, bytes);
        (*env)->DeleteLocalRef(env, string_class);
        if (charset != NULL) {
            (*env)->DeleteLocalRef(env, charset);
        }
        return NULL;
    }
    jstring result = (jstring)(*env)->NewObject(
        env, string_class, ctor, bytes, charset);
    (*env)->DeleteLocalRef(env, bytes);
    (*env)->DeleteLocalRef(env, charset);
    (*env)->DeleteLocalRef(env, string_class);
    return result;
}

static jobjectArray qjsi_wrap_args(
    JNIEnv *env,
    qjsi_java_runtime_t *wrapper,
    size_t argc,
    qjsi_value_t *const *argv) {
    jlongArray handles = (*env)->NewLongArray(env, (jsize)argc);
    if (handles == NULL) {
        return NULL;
    }
    if (argc > 0) {
        jlong *elements = (*env)->GetLongArrayElements(env, handles, NULL);
        if (elements == NULL) {
            (*env)->DeleteLocalRef(env, handles);
            return NULL;
        }
        for (size_t index = 0; index < argc; ++index) {
            qjsi_value_t *retained = NULL;
            if (argv != NULL && argv[index] != NULL) {
                retained = qjsi_value_retain(argv[index]);
            }
            elements[index] = qjsi_value_to_handle(retained);
        }
        (*env)->ReleaseLongArrayElements(env, handles, elements, 0);
    }
    jobjectArray args = (jobjectArray)(*env)->CallObjectMethod(
        env, wrapper->instance, wrapper->wrap_values, handles);
    if ((*env)->ExceptionCheck(env) || args == NULL) {
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionDescribe(env);
            (*env)->ExceptionClear(env);
        }
        jlong *elements = (*env)->GetLongArrayElements(env, handles, NULL);
        if (elements != NULL) {
            for (size_t index = 0; index < argc; ++index) {
                qjsi_value_release(qjsi_value_from_handle(elements[index]));
            }
            (*env)->ReleaseLongArrayElements(env, handles, elements, JNI_ABORT);
        }
        (*env)->DeleteLocalRef(env, handles);
        return NULL;
    }
    (*env)->DeleteLocalRef(env, handles);
    return args;
}

static jobject qjsi_wrap_value(
    JNIEnv *env, qjsi_java_runtime_t *wrapper, qjsi_value_t *value) {
    qjsi_value_t *retained = NULL;
    if (value != NULL) {
        retained = qjsi_value_retain(value);
    }
    jobject wrapped = (*env)->CallObjectMethod(
        env,
        wrapper->instance,
        wrapper->wrap_value,
        qjsi_value_to_handle(retained));
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
        qjsi_value_release(retained);
        return NULL;
    }
    return wrapped;
}

static qjsi_value_t *qjsi_take_java_value(JNIEnv *env, jobject value) {
    if (value == NULL) {
        return NULL;
    }
    jlong handle = (*env)->CallLongMethod(env, value, g_cache.value_take_handle);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
        return NULL;
    }
    return qjsi_value_from_handle(handle);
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

static qjsi_value_t *qjsi_java_host_callback(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)runtime;
    (void)this_value;
    qjsi_java_host_function_t *host = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(host->vm, &attached);
    if (env == NULL) {
        return NULL;
    }

    jobjectArray args = qjsi_wrap_args(env, host->wrapper, argc, argv);
    if (args == NULL) {
        if (attached) {
            (*host->vm)->DetachCurrentThread(host->vm);
        }
        return NULL;
    }
    jobject returned = (*env)->CallObjectMethod(
        env, host->callback, host->invoke, args);
    (*env)->DeleteLocalRef(env, args);

    qjsi_value_t *result = NULL;
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
    } else {
        result = qjsi_take_java_value(env, returned);
        if (returned != NULL) {
            (*env)->DeleteLocalRef(env, returned);
        }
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

    jobject resolve = (*env)->CallStaticObjectMethod(
        env,
        g_cache.module_class,
        g_cache.deferred_resolve_proxy,
        (jlong)(uintptr_t)proxy);
    jobject reject = (*env)->CallStaticObjectMethod(
        env,
        g_cache.module_class,
        g_cache.deferred_reject_proxy,
        (jlong)(uintptr_t)proxy);
    if (resolve == NULL || reject == NULL || (*env)->ExceptionCheck(env)) {
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
        }
        free(proxy);
        qjsi_native_deferred_reject(deferred, "failed to build deferred proxies");
        if (attached) {
            (*host->vm)->DetachCurrentThread(host->vm);
        }
        return;
    }

    jobjectArray args = qjsi_wrap_args(env, host->wrapper, argc, argv);
    if (args == NULL) {
        free(proxy);
        qjsi_native_deferred_reject(deferred, "failed to wrap arguments");
        (*env)->DeleteLocalRef(env, resolve);
        (*env)->DeleteLocalRef(env, reject);
        if (attached) {
            (*host->vm)->DetachCurrentThread(host->vm);
        }
        return;
    }

    (*env)->CallVoidMethod(
        env, host->callback, host->invoke, args, resolve, reject);
    (*env)->DeleteLocalRef(env, args);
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
    jobject argument = qjsi_wrap_value(env, host->wrapper, payload);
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
        free(host);
        return;
    }
    jstring error_string = NULL;
    jobject value_object = NULL;
    if (error != NULL) {
        error_string = (*env)->NewStringUTF(env, error);
        qjsi_value_release(value);
    } else if (value != NULL) {
        /* Transfer ownership into the Kotlin wrapper. */
        value_object = (*env)->CallObjectMethod(
            env,
            host->wrapper->instance,
            host->wrapper->wrap_value,
            qjsi_value_to_handle(value));
        if ((*env)->ExceptionCheck(env) || value_object == NULL) {
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionDescribe(env);
                (*env)->ExceptionClear(env);
            }
            qjsi_value_release(value);
            value_object = NULL;
        }
    }
    (*env)->CallVoidMethod(
        env, host->callback, host->on_result, value_object, error_string);
    if (value_object != NULL) {
        (*env)->DeleteLocalRef(env, value_object);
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

static qjsi_status_t qjsi_fill_argv_from_handles(
    JNIEnv *env,
    jlongArray argument_handles,
    qjsi_value_t ***out_argv,
    size_t *out_argc,
    qjsi_value_t ***out_storage) {
    *out_argv = NULL;
    *out_argc = 0;
    *out_storage = NULL;
    if (argument_handles == NULL) {
        return QJSI_OK;
    }
    jsize count = (*env)->GetArrayLength(env, argument_handles);
    if (count <= 0) {
        return QJSI_OK;
    }
    qjsi_value_t **storage = calloc((size_t)count, sizeof(*storage));
    if (storage == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    jlong *handles = (*env)->GetLongArrayElements(env, argument_handles, NULL);
    if (handles == NULL) {
        free(storage);
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    for (jsize index = 0; index < count; ++index) {
        storage[index] = qjsi_value_from_handle(handles[index]);
    }
    (*env)->ReleaseLongArrayElements(env, argument_handles, handles, JNI_ABORT);
    *out_storage = storage;
    *out_argv = storage;
    *out_argc = (size_t)count;
    return QJSI_OK;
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
    wrapper->wrap_values = (*env)->GetMethodID(
        env, runtime_class, "wrapValues", "([J)[Lcom/an3park/qjsi/QJSIValue;");
    wrapper->wrap_value = (*env)->GetMethodID(
        env, runtime_class, "wrapValue", "(J)Lcom/an3park/qjsi/QJSIValue;");
    (*env)->DeleteLocalRef(env, runtime_class);
    if (wrapper->instance == NULL || wrapper->schedule_pump == NULL ||
        wrapper->resolve_worker_script == NULL || wrapper->wrap_values == NULL ||
        wrapper->wrap_value == NULL) {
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
    return (jlong)(intptr_t)wrapper;
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeDestroy(
    JNIEnv *env, jobject instance, jlong handle) {
    (void)instance;
    qjsi_java_runtime_t *wrapper = qjsi_wrapper_from_handle(handle);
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
    qjsi_java_runtime_t *wrapper = qjsi_wrapper_from_handle(handle);
    qjsi_status_t status = wrapper == NULL
        ? QJSI_ERROR_INVALID_ARGUMENT
        : qjsi_runtime_pump(wrapper->runtime);
    if (status != QJSI_OK && status != QJSI_ERROR_RUNTIME_STOPPED) {
        qjsi_throw(env, wrapper == NULL ? NULL : wrapper->runtime, status);
    }
}

JNIEXPORT jlong JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeEvaluate(
    JNIEnv *env, jobject instance, jlong handle, jstring source, jstring filename) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(handle);
    if (runtime == NULL || source == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return 0;
    }
    const char *source_utf8 = (*env)->GetStringUTFChars(env, source, NULL);
    const char *filename_utf8 = filename == NULL
        ? "<kotlin>" : (*env)->GetStringUTFChars(env, filename, NULL);
    if (source_utf8 == NULL || filename_utf8 == NULL) {
        if (source_utf8 != NULL) {
            (*env)->ReleaseStringUTFChars(env, source, source_utf8);
        }
        return 0;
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
        return 0;
    }
    return qjsi_value_to_handle(value);
}

JNIEXPORT jlong JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeNewBool(
    JNIEnv *env, jobject instance, jlong handle, jboolean value) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(handle);
    if (runtime == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return 0;
    }
    qjsi_value_t *result = NULL;
    qjsi_status_t status = qjsi_new_bool(runtime, value == JNI_TRUE, &result);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
        return 0;
    }
    return qjsi_value_to_handle(result);
}

JNIEXPORT jlong JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeNewNumber(
    JNIEnv *env, jobject instance, jlong handle, jdouble value) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(handle);
    if (runtime == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return 0;
    }
    qjsi_value_t *result = NULL;
    qjsi_status_t status = qjsi_new_number(runtime, value, &result);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
        return 0;
    }
    return qjsi_value_to_handle(result);
}

JNIEXPORT jlong JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeNewString(
    JNIEnv *env, jobject instance, jlong handle, jstring value) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(handle);
    if (runtime == NULL || value == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return 0;
    }
    const char *utf8 = (*env)->GetStringUTFChars(env, value, NULL);
    if (utf8 == NULL) {
        return 0;
    }
    qjsi_value_t *result = NULL;
    qjsi_status_t status = qjsi_new_string(runtime, utf8, &result);
    (*env)->ReleaseStringUTFChars(env, value, utf8);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
        return 0;
    }
    return qjsi_value_to_handle(result);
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
    jlong value_handle) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(runtime_handle);
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    qjsi_value_t *value = qjsi_value_from_handle(value_handle);
    if (runtime == NULL || module == NULL || name == NULL || value == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }
    const char *name_utf8 = (*env)->GetStringUTFChars(env, name, NULL);
    if (name_utf8 == NULL) {
        return;
    }
    qjsi_status_t status = qjsi_native_module_export_value(module, name_utf8, value);
    (*env)->ReleaseStringUTFChars(env, name, name_utf8);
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
    qjsi_java_runtime_t *wrapper = qjsi_wrapper_from_handle(runtime_handle);
    qjsi_runtime_t *runtime = wrapper == NULL ? NULL : wrapper->runtime;
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (wrapper == NULL || module == NULL || name == NULL || callback == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }
    qjsi_java_host_function_t *host = calloc(1, sizeof(*host));
    if (host == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_OUT_OF_MEMORY);
        return;
    }
    if ((*env)->GetJavaVM(env, &host->vm) != JNI_OK) {
        free(host);
        qjsi_throw(env, runtime, QJSI_ERROR_RUNTIME_STOPPED);
        return;
    }
    host->wrapper = wrapper;
    host->callback = (*env)->NewGlobalRef(env, callback);
    jclass callback_class = (*env)->GetObjectClass(env, callback);
    host->invoke = (*env)->GetMethodID(
        env,
        callback_class,
        "invoke",
        "([Lcom/an3park/qjsi/QJSIValue;)Lcom/an3park/qjsi/QJSIValue;");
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
        qjsi_java_host_finalize(host);
        return;
    }
    qjsi_status_t status = qjsi_native_module_export_function(
        module,
        name_utf8,
        0,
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
    qjsi_java_runtime_t *wrapper = qjsi_wrapper_from_handle(runtime_handle);
    qjsi_runtime_t *runtime = wrapper == NULL ? NULL : wrapper->runtime;
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (wrapper == NULL || module == NULL || name == NULL || callback == NULL) {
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
    host->wrapper = wrapper;
    host->callback = (*env)->NewGlobalRef(env, callback);
    jclass callback_class = (*env)->GetObjectClass(env, callback);
    host->invoke = (*env)->GetMethodID(
        env,
        callback_class,
        "invoke",
        "([Lcom/an3park/qjsi/QJSIValue;Lkotlin/jvm/functions/Function1;Lkotlin/jvm/functions/Function1;)V");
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
        0,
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
    qjsi_java_runtime_t *wrapper = qjsi_wrapper_from_handle(runtime_handle);
    qjsi_runtime_t *runtime = wrapper == NULL ? NULL : wrapper->runtime;
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (wrapper == NULL || module == NULL || event == NULL || listener == NULL) {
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
    host->wrapper = wrapper;
    host->callback = (*env)->NewGlobalRef(env, listener);
    jclass callback_class = (*env)->GetObjectClass(env, listener);
    host->on_event = (*env)->GetMethodID(
        env, callback_class, "onEvent", "(Lcom/an3park/qjsi/QJSIValue;)V");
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
    jlong payload_handle) {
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
    qjsi_value_t *payload = qjsi_value_from_handle(payload_handle);
    qjsi_status_t status = qjsi_native_module_emit(module, event_utf8, payload);
    (*env)->ReleaseStringUTFChars(env, event, event_utf8);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
    }
}

JNIEXPORT jlong JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeCall(
    JNIEnv *env,
    jobject instance,
    jlong runtime_handle,
    jlong module_handle,
    jstring name,
    jlongArray argument_handles) {
    (void)instance;
    qjsi_runtime_t *runtime = qjsi_runtime_from_handle(runtime_handle);
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (runtime == NULL || module == NULL || name == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return 0;
    }
    const char *name_utf8 = (*env)->GetStringUTFChars(env, name, NULL);
    if (name_utf8 == NULL) {
        return 0;
    }
    qjsi_value_t **argv = NULL;
    qjsi_value_t **storage = NULL;
    size_t argc = 0;
    qjsi_status_t status = qjsi_fill_argv_from_handles(
        env, argument_handles, &argv, &argc, &storage);
    if (status != QJSI_OK) {
        (*env)->ReleaseStringUTFChars(env, name, name_utf8);
        qjsi_throw(env, runtime, status);
        return 0;
    }
    qjsi_value_t *result = NULL;
    status = qjsi_native_module_call(module, name_utf8, argc, argv, &result);
    (*env)->ReleaseStringUTFChars(env, name, name_utf8);
    free(storage);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
        return 0;
    }
    return qjsi_value_to_handle(result);
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSINativeModule_nativeCallAsync(
    JNIEnv *env,
    jobject instance,
    jlong runtime_handle,
    jlong module_handle,
    jstring name,
    jlongArray argument_handles,
    jobject callback) {
    (void)instance;
    qjsi_java_runtime_t *wrapper = qjsi_wrapper_from_handle(runtime_handle);
    qjsi_runtime_t *runtime = wrapper == NULL ? NULL : wrapper->runtime;
    qjsi_native_module_t *module = (qjsi_native_module_t *)(uintptr_t)module_handle;
    if (wrapper == NULL || module == NULL || name == NULL || callback == NULL) {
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
    host->wrapper = wrapper;
    host->callback = (*env)->NewGlobalRef(env, callback);
    jclass callback_class = (*env)->GetObjectClass(env, callback);
    host->on_result = (*env)->GetMethodID(
        env,
        callback_class,
        "onResult",
        "(Lcom/an3park/qjsi/QJSIValue;Ljava/lang/String;)V");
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
    qjsi_value_t **argv = NULL;
    qjsi_value_t **storage = NULL;
    size_t argc = 0;
    qjsi_status_t status = qjsi_fill_argv_from_handles(
        env, argument_handles, &argv, &argc, &storage);
    if (status != QJSI_OK) {
        (*env)->ReleaseStringUTFChars(env, name, name_utf8);
        (*env)->DeleteGlobalRef(env, host->callback);
        free(host);
        qjsi_throw(env, runtime, status);
        return;
    }
    status = qjsi_native_module_call_async(
        module,
        name_utf8,
        argc,
        argv,
        qjsi_java_async_result_fn,
        host);
    (*env)->ReleaseStringUTFChars(env, name, name_utf8);
    free(storage);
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
    JNIEnv *env, jclass clazz, jlong proxy_handle, jlong value_handle) {
    (void)env;
    (void)clazz;
    qjsi_java_deferred_proxy_t *proxy =
        (qjsi_java_deferred_proxy_t *)(uintptr_t)proxy_handle;
    if (proxy == NULL) {
        return;
    }
    qjsi_native_deferred_t *deferred = atomic_exchange(&proxy->deferred, NULL);
    if (deferred == NULL) {
        qjsi_value_release(qjsi_value_from_handle(value_handle));
        return;
    }
    free(proxy);
    qjsi_value_t *value = qjsi_value_from_handle(value_handle);
    qjsi_status_t status = qjsi_native_deferred_resolve(deferred, value);
    qjsi_value_release(value);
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

JNIEXPORT jint JNICALL
Java_com_an3park_qjsi_QJSIValue_nativeType(JNIEnv *env, jclass clazz, jlong handle) {
    (void)env;
    (void)clazz;
    qjsi_value_t *value = qjsi_value_from_handle(handle);
    if (value == NULL) {
        return (jint)QJSI_TYPE_UNDEFINED;
    }
    return (jint)qjsi_value_type(value);
}

JNIEXPORT jboolean JNICALL
Java_com_an3park_qjsi_QJSIValue_nativeToBoolean(
    JNIEnv *env, jclass clazz, jlong handle) {
    (void)clazz;
    qjsi_value_t *value = qjsi_value_from_handle(handle);
    if (value == NULL) {
        qjsi_throw(env, NULL, QJSI_ERROR_INVALID_ARGUMENT);
        return JNI_FALSE;
    }
    bool result = false;
    qjsi_status_t status = qjsi_to_bool(value, &result);
    if (status != QJSI_OK) {
        qjsi_throw(env, qjsi_value_runtime(value), status);
        return JNI_FALSE;
    }
    return result ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jdouble JNICALL
Java_com_an3park_qjsi_QJSIValue_nativeToNumber(
    JNIEnv *env, jclass clazz, jlong handle) {
    (void)clazz;
    qjsi_value_t *value = qjsi_value_from_handle(handle);
    if (value == NULL) {
        qjsi_throw(env, NULL, QJSI_ERROR_INVALID_ARGUMENT);
        return 0.0;
    }
    double result = 0.0;
    qjsi_status_t status = qjsi_to_number(value, &result);
    if (status != QJSI_OK) {
        qjsi_throw(env, qjsi_value_runtime(value), status);
        return 0.0;
    }
    return result;
}

JNIEXPORT jstring JNICALL
Java_com_an3park_qjsi_QJSIValue_nativeToString(
    JNIEnv *env, jclass clazz, jlong handle) {
    (void)clazz;
    qjsi_value_t *value = qjsi_value_from_handle(handle);
    if (value == NULL) {
        qjsi_throw(env, NULL, QJSI_ERROR_INVALID_ARGUMENT);
        return NULL;
    }
    char *utf8 = NULL;
    size_t length = 0;
    qjsi_status_t status = qjsi_to_string(value, &utf8, &length);
    if (status != QJSI_OK) {
        qjsi_throw(env, qjsi_value_runtime(value), status);
        return NULL;
    }
    jstring result = qjsi_new_jstring_utf8(env, utf8, length);
    qjsi_string_free(utf8);
    return result;
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSIValue_nativeRelease(
    JNIEnv *env, jclass clazz, jlong handle) {
    (void)env;
    (void)clazz;
    qjsi_value_release(qjsi_value_from_handle(handle));
}
