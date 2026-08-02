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

typedef struct qjsi_java_module_loader {
    JavaVM *vm;
    jobject callback;
    jmethodID load;
} qjsi_java_module_loader_t;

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

static qjsi_status_t qjsi_java_module_load(
    qjsi_runtime_t *runtime,
    const char *module_name,
    char **out_source,
    size_t *out_length,
    void *user_data) {
    (void)runtime;
    qjsi_java_module_loader_t *loader = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(loader->vm, &attached);
    if (env == NULL || module_name == NULL || out_source == NULL) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }

    jstring name = (*env)->NewStringUTF(env, module_name);
    if (name == NULL) {
        if (attached) {
            (*loader->vm)->DetachCurrentThread(loader->vm);
        }
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    jstring returned = (jstring)(*env)->CallObjectMethod(
        env, loader->callback, loader->load, name);
    (*env)->DeleteLocalRef(env, name);

    qjsi_status_t status = QJSI_ERROR_INVALID_ARGUMENT;
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
        status = QJSI_ERROR_JS_EXCEPTION;
    } else if (returned != NULL) {
        const char *characters = (*env)->GetStringUTFChars(env, returned, NULL);
        if (characters == NULL) {
            status = QJSI_ERROR_OUT_OF_MEMORY;
        } else {
            *out_source = strdup(characters);
            (*env)->ReleaseStringUTFChars(env, returned, characters);
            if (*out_source == NULL) {
                status = QJSI_ERROR_OUT_OF_MEMORY;
            } else {
                if (out_length != NULL) {
                    *out_length = strlen(*out_source);
                }
                status = QJSI_OK;
            }
        }
        (*env)->DeleteLocalRef(env, returned);
    }
    if (attached) {
        (*loader->vm)->DetachCurrentThread(loader->vm);
    }
    return status;
}

static void qjsi_java_module_finalize(void *user_data) {
    qjsi_java_module_loader_t *loader = user_data;
    bool attached = false;
    JNIEnv *env = qjsi_get_env(loader->vm, &attached);
    if (env != NULL) {
        (*env)->DeleteGlobalRef(env, loader->callback);
    }
    if (attached) {
        (*loader->vm)->DetachCurrentThread(loader->vm);
    }
    free(loader);
}

static jstring qjsi_java_eval_to_string(
    JNIEnv *env,
    qjsi_runtime_t *runtime,
    const char *source_utf8,
    const char *filename_utf8,
    bool as_module) {
    qjsi_value_t *value = NULL;
    qjsi_status_t status = as_module
        ? qjsi_eval_module(runtime, source_utf8, filename_utf8, &value)
        : qjsi_eval(runtime, source_utf8, filename_utf8, &value);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
        return NULL;
    }

    if (as_module) {
        qjsi_value_t *default_export = NULL;
        if (qjsi_get_property(value, "default", &default_export) == QJSI_OK &&
            default_export != NULL &&
            qjsi_value_type(default_export) != QJSI_TYPE_UNDEFINED) {
            qjsi_value_release(value);
            value = default_export;
        } else {
            qjsi_value_release(default_export);
        }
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
Java_com_an3park_qjsi_QJSIRuntime_nativeCreate(JNIEnv *env, jobject instance) {
    (void)instance;
    qjsi_runtime_t *runtime = NULL;
    qjsi_status_t status = qjsi_runtime_create(NULL, &runtime);
    if (status != QJSI_OK) {
        qjsi_throw(env, runtime, status);
        return 0;
    }
    return (jlong)(intptr_t)runtime;
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeDestroy(
    JNIEnv *env, jobject instance, jlong handle) {
    (void)env;
    (void)instance;
    qjsi_runtime_destroy((qjsi_runtime_t *)(intptr_t)handle);
}

JNIEXPORT jstring JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeEvaluate(
    JNIEnv *env, jobject instance, jlong handle, jstring source, jstring filename) {
    (void)instance;
    qjsi_runtime_t *runtime = (qjsi_runtime_t *)(intptr_t)handle;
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

    jstring result = qjsi_java_eval_to_string(
        env, runtime, source_utf8, filename_utf8, false);
    (*env)->ReleaseStringUTFChars(env, source, source_utf8);
    if (filename != NULL) {
        (*env)->ReleaseStringUTFChars(env, filename, filename_utf8);
    }
    return result;
}

JNIEXPORT jstring JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeEvaluateModule(
    JNIEnv *env, jobject instance, jlong handle, jstring source, jstring filename) {
    (void)instance;
    qjsi_runtime_t *runtime = (qjsi_runtime_t *)(intptr_t)handle;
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

    jstring result = qjsi_java_eval_to_string(
        env, runtime, source_utf8, filename_utf8, true);
    (*env)->ReleaseStringUTFChars(env, source, source_utf8);
    if (filename != NULL) {
        (*env)->ReleaseStringUTFChars(env, filename, filename_utf8);
    }
    return result;
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeSetModuleLoader(
    JNIEnv *env,
    jobject instance,
    jlong handle,
    jobject callback) {
    (void)instance;
    qjsi_runtime_t *runtime = (qjsi_runtime_t *)(intptr_t)handle;
    if (runtime == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_INVALID_ARGUMENT);
        return;
    }
    if (callback == NULL) {
        qjsi_status_t status = qjsi_runtime_set_module_loader(runtime, NULL);
        if (status != QJSI_OK) {
            qjsi_throw(env, runtime, status);
        }
        return;
    }

    qjsi_java_module_loader_t *loader = calloc(1, sizeof(*loader));
    if (loader == NULL) {
        qjsi_throw(env, runtime, QJSI_ERROR_OUT_OF_MEMORY);
        return;
    }
    if ((*env)->GetJavaVM(env, &loader->vm) != JNI_OK) {
        free(loader);
        qjsi_throw(env, runtime, QJSI_ERROR_RUNTIME_STOPPED);
        return;
    }
    loader->callback = (*env)->NewGlobalRef(env, callback);
    jclass callback_class = (*env)->GetObjectClass(env, callback);
    loader->load = (*env)->GetMethodID(
        env, callback_class, "load", "(Ljava/lang/String;)Ljava/lang/String;");
    (*env)->DeleteLocalRef(env, callback_class);
    if (loader->callback == NULL || loader->load == NULL) {
        if (loader->callback != NULL) {
            (*env)->DeleteGlobalRef(env, loader->callback);
        }
        free(loader);
        return;
    }

    qjsi_module_loader_t callbacks = {
        .load = qjsi_java_module_load,
        .user_data = loader,
        .finalize = qjsi_java_module_finalize,
    };
    qjsi_status_t status = qjsi_runtime_set_module_loader(runtime, &callbacks);
    if (status != QJSI_OK) {
        qjsi_java_module_finalize(loader);
        qjsi_throw(env, runtime, status);
    }
}

JNIEXPORT void JNICALL
Java_com_an3park_qjsi_QJSIRuntime_nativeInstallFunction(
    JNIEnv *env,
    jobject instance,
    jlong handle,
    jstring name,
    jobject callback) {
    (void)instance;
    qjsi_runtime_t *runtime = (qjsi_runtime_t *)(intptr_t)handle;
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
