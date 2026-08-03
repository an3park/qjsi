#include <jni.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "qjsi/qjsi.h"

typedef struct qjsi_java_host_function {
    JavaVM *vm;
    jobject callback;
    jmethodID invoke;
} qjsi_java_host_function_t;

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
    (void)this_value;
    qjsi_java_host_function_t *host = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(host->vm, &attached);
    if (env == NULL) {
        return NULL;
    }

    jstring argument = NULL;
    char *utf8 = NULL;
    if (argc > 0 && qjsi_to_string(argv[0], &utf8, NULL) == QJSI_OK) {
        argument = (*env)->NewStringUTF(env, utf8);
        qjsi_string_free(utf8);
    }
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
    qjsi_java_runtime_t *wrapper = (qjsi_java_runtime_t *)(intptr_t)handle;
    qjsi_runtime_t *runtime = wrapper == NULL ? NULL : wrapper->runtime;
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

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeInstallFunction(
    JNIEnv *env,
    jobject instance,
    jlong handle,
    jstring name,
    jobject callback) {
    (void)instance;
    qjsi_java_runtime_t *wrapper = (qjsi_java_runtime_t *)(intptr_t)handle;
    qjsi_runtime_t *runtime = wrapper == NULL ? NULL : wrapper->runtime;
    if (runtime == NULL || name == NULL || callback == NULL) {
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
    host->callback = (*env)->NewGlobalRef(env, callback);
    jclass callback_class = (*env)->GetObjectClass(env, callback);
    host->invoke = (*env)->GetMethodID(
        env, callback_class, "invoke", "(Ljava/lang/String;)Ljava/lang/String;");
    (*env)->DeleteLocalRef(env, callback_class);
    if (host->callback == NULL || host->invoke == NULL) {
        if (host->callback != NULL) {
            (*env)->DeleteGlobalRef(env, host->callback);
        }
        free(host);
        return;
    }

    const char *name_utf8 = (*env)->GetStringUTFChars(env, name, NULL);
    if (name_utf8 == NULL) {
        qjsi_java_host_finalize(host);
        return;
    }
    qjsi_value_t *function = NULL;
    qjsi_status_t status = qjsi_new_host_function(
        runtime,
        name_utf8,
        1,
        qjsi_java_host_callback,
        host,
        qjsi_java_host_finalize,
        &function);
    if (status == QJSI_OK) {
        status = qjsi_set_global(runtime, name_utf8, function);
        qjsi_value_release(function);
    }
    (*env)->ReleaseStringUTFChars(env, name, name_utf8);
    if (status != QJSI_OK) {
        if (function == NULL) {
            qjsi_java_host_finalize(host);
        }
        qjsi_throw(env, runtime, status);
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
