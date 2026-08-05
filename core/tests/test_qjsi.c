#include "qjsi/qjsi.h"
#include "qjsi_console.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(expression) do { \
    if (!(expression)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", \
            __FILE__, __LINE__, #expression); \
        exit(1); \
    } \
} while (0)

#define CHECK_OK(expression) do { \
    qjsi_status_t status_ = (expression); \
    if (status_ != QJSI_OK) { \
        fprintf(stderr, "QJSI failure at %s:%d: %s (%d)\n", \
            __FILE__, __LINE__, qjsi_status_string(status_), status_); \
        exit(1); \
    } \
} while (0)

typedef struct signal_state {
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    bool called;
    int calls;
    bool on_js_thread;
    double number;
    char *string;
} signal_state_t;

static void signal_state_init(signal_state_t *state) {
    memset(state, 0, sizeof(*state));
    CHECK(pthread_mutex_init(&state->mutex, NULL) == 0);
    CHECK(pthread_cond_init(&state->condition, NULL) == 0);
}

static void signal_state_destroy(signal_state_t *state) {
    free(state->string);
    pthread_cond_destroy(&state->condition);
    pthread_mutex_destroy(&state->mutex);
}

static void signal_state_wait(signal_state_t *state, const char *label) {
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 2;
    pthread_mutex_lock(&state->mutex);
    while (!state->called) {
        if (pthread_cond_timedwait(
                &state->condition, &state->mutex, &deadline) != 0) {
            fprintf(stderr, "Timed out waiting for %s\n", label);
            CHECK(false);
        }
    }
    pthread_mutex_unlock(&state->mutex);
}

static void signal_state_pump(
    qjsi_runtime_t *runtime, signal_state_t *state) {
    int64_t attempts = 2000;
    while (attempts-- > 0) {
        pthread_mutex_lock(&state->mutex);
        bool called = state->called;
        pthread_mutex_unlock(&state->mutex);
        if (called) {
            return;
        }
        CHECK_OK(qjsi_runtime_pump(runtime));
        struct timespec pause = {.tv_nsec = 1000 * 1000};
        nanosleep(&pause, NULL);
    }
    CHECK(false);
}

static qjsi_value_t *add_callback(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    (void)user_data;
    double total = 0;
    for (size_t index = 0; index < argc; index++) {
        CHECK_OK(qjsi_to_number(argv[index], &total));
    }
    qjsi_value_t *result = NULL;
    CHECK_OK(qjsi_new_number(runtime, total + 1, &result));
    return result;
}

static qjsi_value_t *signal_callback(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    signal_state_t *state = user_data;
    pthread_mutex_lock(&state->mutex);
    state->called = true;
    state->calls++;
    state->on_js_thread = qjsi_runtime_is_js_thread(runtime);
    if (argc > 0 && qjsi_value_type(argv[0]) == QJSI_TYPE_NUMBER) {
        CHECK_OK(qjsi_to_number(argv[0], &state->number));
    } else if (argc > 0) {
        CHECK_OK(qjsi_to_string(argv[0], &state->string, NULL));
    }
    pthread_cond_signal(&state->condition);
    pthread_mutex_unlock(&state->mutex);
    return NULL;
}

typedef struct host_object_state {
    double count;
} host_object_state_t;

static qjsi_value_t *host_object_get(
    qjsi_runtime_t *runtime, const char *property, void *user_data) {
    host_object_state_t *state = user_data;
    qjsi_value_t *result = NULL;
    if (strcmp(property, "count") == 0) {
        CHECK_OK(qjsi_new_number(runtime, state->count, &result));
    }
    return result;
}

static bool host_object_set(
    qjsi_runtime_t *runtime,
    const char *property,
    qjsi_value_t *value,
    void *user_data) {
    (void)runtime;
    host_object_state_t *state = user_data;
    return strcmp(property, "count") == 0 &&
        qjsi_to_number(value, &state->count) == QJSI_OK;
}

static void host_object_finalize(void *user_data) {
    free(user_data);
}

static void posted_task(qjsi_runtime_t *runtime, void *user_data) {
    signal_state_t *state = user_data;
    pthread_mutex_lock(&state->mutex);
    state->called = true;
    state->on_js_thread = qjsi_runtime_is_js_thread(runtime);
    pthread_cond_signal(&state->condition);
    pthread_mutex_unlock(&state->mutex);
}

static void report_unhandled_exception(
    qjsi_runtime_t *runtime, const char *message, void *user_data) {
    (void)runtime;
    (void)user_data;
    fprintf(stderr, "Unhandled JavaScript exception: %s\n", message);
}

static void test_eval_and_values(qjsi_runtime_t *runtime) {
    qjsi_value_t *value = NULL;
    CHECK_OK(qjsi_eval(runtime, "1 + 2", "values.js", &value));
    CHECK(qjsi_value_type(value) == QJSI_TYPE_NUMBER);
    double number = 0;
    CHECK_OK(qjsi_to_number(value, &number));
    CHECK(fabs(number - 3) < 0.00001);
    CHECK(qjsi_value_retain(value) == value);
    qjsi_value_release(value);
    qjsi_value_release(value);

    CHECK(qjsi_eval(runtime, "throw new Error('expected')", "error.js", NULL) ==
        QJSI_ERROR_JS_EXCEPTION);
    CHECK(strstr(qjsi_last_exception(runtime), "expected") != NULL);
}

static void test_host_function(qjsi_runtime_t *runtime) {
    qjsi_value_t *function = NULL;
    CHECK_OK(qjsi_new_host_function(
        runtime, "nativeAdd", 1, add_callback, NULL, NULL, &function));
    CHECK_OK(qjsi_set_global(runtime, "nativeAdd", function));
    qjsi_value_release(function);

    qjsi_value_t *result = NULL;
    CHECK_OK(qjsi_eval(runtime, "nativeAdd(41)", "host-function.js", &result));
    double number = 0;
    CHECK_OK(qjsi_to_number(result, &number));
    CHECK(number == 42);
    qjsi_value_release(result);
}

static void test_host_object(qjsi_runtime_t *runtime) {
    host_object_state_t *state = calloc(1, sizeof(*state));
    CHECK(state != NULL);
    state->count = 7;
    qjsi_host_object_callbacks_t callbacks = {
        .get = host_object_get,
        .set = host_object_set,
        .finalize = host_object_finalize,
    };
    qjsi_value_t *object = NULL;
    CHECK_OK(qjsi_new_host_object(runtime, &callbacks, state, &object));
    CHECK_OK(qjsi_set_global(runtime, "nativeState", object));
    qjsi_value_release(object);

    qjsi_value_t *result = NULL;
    CHECK_OK(qjsi_eval(
        runtime,
        "nativeState.count = nativeState.count + 5; nativeState.count",
        "host-object.js",
        &result));
    double number = 0;
    CHECK_OK(qjsi_to_number(result, &number));
    CHECK(number == 12 && state->count == 12);
    qjsi_value_release(result);
}

static void install_signal(
    qjsi_runtime_t *runtime, signal_state_t *state) {
    qjsi_value_t *function = NULL;
    CHECK_OK(qjsi_new_host_function(
        runtime, "nativeSignal", 1, signal_callback, state, NULL, &function));
    CHECK_OK(qjsi_set_global(runtime, "nativeSignal", function));
    qjsi_value_release(function);
}

static void test_event_loop(qjsi_runtime_t *runtime, bool pump) {
    signal_state_t timer;
    signal_state_init(&timer);
    install_signal(runtime, &timer);
    CHECK_OK(qjsi_eval(
        runtime, "setTimeout(() => nativeSignal(42), 10)", "timer.js", NULL));
    if (pump) signal_state_pump(runtime, &timer);
    else signal_state_wait(&timer, "timer");
    CHECK(timer.on_js_thread && timer.number == 42);
    signal_state_destroy(&timer);

    signal_state_t ordering;
    signal_state_init(&ordering);
    install_signal(runtime, &ordering);
    CHECK_OK(qjsi_eval(runtime,
        "const order = [];"
        "Promise.resolve().then(() => order.push('promise'));"
        "queueMicrotask(() => order.push('microtask'));"
        "setTimeout(() => nativeSignal(order.join(',')), 5);",
        "microtasks.js",
        NULL));
    if (pump) signal_state_pump(runtime, &ordering);
    else signal_state_wait(&ordering, "microtask ordering");
    CHECK(ordering.string != NULL);
    CHECK(strcmp(ordering.string, "promise,microtask") == 0);
    signal_state_destroy(&ordering);

    signal_state_t interval;
    signal_state_init(&interval);
    install_signal(runtime, &interval);
    CHECK_OK(qjsi_eval(runtime,
        "const intervalId = setInterval(() => {"
        "  clearInterval(intervalId); nativeSignal(1);"
        "}, 1);",
        "interval.js",
        NULL));
    if (pump) signal_state_pump(runtime, &interval);
    else signal_state_wait(&interval, "interval");
    struct timespec pause = {.tv_nsec = 20 * 1000 * 1000};
    nanosleep(&pause, NULL);
    pthread_mutex_lock(&interval.mutex);
    CHECK(interval.calls == 1);
    pthread_mutex_unlock(&interval.mutex);
    signal_state_destroy(&interval);
}

static void test_post(qjsi_runtime_t *runtime, bool pump) {
    signal_state_t state;
    signal_state_init(&state);
    CHECK_OK(qjsi_runtime_post(runtime, posted_task, &state));
    if (pump) signal_state_pump(runtime, &state);
    else signal_state_wait(&state, "posted task");
    CHECK(state.on_js_thread);
    signal_state_destroy(&state);
}

static void worker_script_resolver(
    qjsi_runtime_t *runtime,
    const char *specifier,
    qjsi_worker_script_request_t *request,
    void *user_data) {
    (void)runtime;
    (void)user_data;
    const char *source = NULL;
    if (strcmp(specifier, "echo.js") == 0) {
        source = "onmessage = e => postMessage({ answer: e.data.value * 2 });";
    } else if (strcmp(specifier, "nested.js") == 0) {
        source =
            "const child = new Worker('echo.js');"
            "child.onmessage = e => postMessage(e.data.answer);"
            "child.postMessage({ value: 5 });";
    } else if (strcmp(specifier, "broken.js") == 0) {
        source = "function {";
    } else if (strcmp(specifier, "loop.js") == 0) {
        source = "for (;;) {}";
    } else if (strcmp(specifier, "native-module-worker.js") == 0) {
        source =
            "const mod = loadNativeModule('testmod');"
            "postMessage(mod.value);";
    } else if (strcmp(specifier, "bridge-module-worker.js") == 0) {
        source =
            "const mod = loadNativeModule('bridge');"
            "postMessage(mod.answer);";
    } else if (strcmp(specifier, "missing.js") == 0) {
        qjsi_worker_script_request_reject(request, "missing worker script");
        return;
    }
    if (source == NULL) {
        qjsi_worker_script_request_reject(request, "unknown worker script");
        return;
    }
    qjsi_worker_script_request_resolve(request, source, 0);
}

typedef struct async_resolve_state {
    qjsi_worker_script_request_t *request;
    char *source;
} async_resolve_state_t;

static void *async_resolve_thread(void *opaque) {
    async_resolve_state_t *state = opaque;
    struct timespec pause = {.tv_nsec = 5 * 1000 * 1000};
    nanosleep(&pause, NULL);
    qjsi_worker_script_request_resolve(state->request, state->source, 0);
    free(state->source);
    free(state);
    return NULL;
}

static void async_worker_script_resolver(
    qjsi_runtime_t *runtime,
    const char *specifier,
    qjsi_worker_script_request_t *request,
    void *user_data) {
    (void)runtime;
    (void)user_data;
    if (strcmp(specifier, "async-echo.js") != 0) {
        qjsi_worker_script_request_reject(request, "unknown worker script");
        return;
    }
    async_resolve_state_t *state = calloc(1, sizeof(*state));
    CHECK(state != NULL);
    state->request = request;
    state->source = strdup(
        "onmessage = e => postMessage({ answer: e.data.value * 2 });");
    CHECK(state->source != NULL);
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, async_resolve_thread, state) == 0);
    CHECK(pthread_detach(thread) == 0);
}

static void test_workers(qjsi_runtime_t *runtime) {
    signal_state_t echo;
    signal_state_init(&echo);
    install_signal(runtime, &echo);
    CHECK_OK(qjsi_eval(
        runtime,
        "const echoWorker = new Worker('echo.js');"
        "echoWorker.onmessage = e => nativeSignal(e.data.answer);"
        "echoWorker.postMessage({ value: 21 });",
        "worker-echo.js",
        NULL));
    signal_state_pump(runtime, &echo);
    CHECK(echo.number == 42);
    signal_state_destroy(&echo);

    signal_state_t nested;
    signal_state_init(&nested);
    install_signal(runtime, &nested);
    CHECK_OK(qjsi_eval(
        runtime,
        "const nestedWorker = new Worker('nested.js');"
        "nestedWorker.onmessage = e => nativeSignal(e.data);",
        "worker-nested.js",
        NULL));
    signal_state_pump(runtime, &nested);
    CHECK(nested.number == 10);
    signal_state_destroy(&nested);

    signal_state_t error;
    signal_state_init(&error);
    install_signal(runtime, &error);
    CHECK_OK(qjsi_eval(
        runtime,
        "const brokenWorker = new Worker('broken.js');"
        "brokenWorker.onerror = e => nativeSignal(e.message);",
        "worker-error.js",
        NULL));
    signal_state_pump(runtime, &error);
    CHECK(error.string != NULL);
    signal_state_destroy(&error);

    CHECK(qjsi_eval(
        runtime,
        "echoWorker.postMessage(() => {});",
        "worker-clone-error.js",
        NULL) == QJSI_ERROR_JS_EXCEPTION);
    CHECK_OK(qjsi_eval(
        runtime,
        "const stoppedWorker = new Worker('echo.js');"
        "stoppedWorker.terminate();",
        "worker-terminate.js",
        NULL));

    CHECK_OK(qjsi_eval(
        runtime,
        "const loopWorker = new Worker('loop.js');",
        "worker-loop.js",
        NULL));
    struct timespec pause = {.tv_nsec = 10 * 1000 * 1000};
    nanosleep(&pause, NULL);
    CHECK_OK(qjsi_eval(
        runtime, "loopWorker.terminate()", "worker-interrupt.js", NULL));

    signal_state_t missing;
    signal_state_init(&missing);
    install_signal(runtime, &missing);
    CHECK_OK(qjsi_eval(
        runtime,
        "const missingWorker = new Worker('missing.js');"
        "missingWorker.onerror = e => nativeSignal(e.message);",
        "worker-missing.js",
        NULL));
    signal_state_pump(runtime, &missing);
    CHECK(missing.string != NULL);
    signal_state_destroy(&missing);
}

static void test_async_workers(qjsi_runtime_t *runtime) {
    signal_state_t echo;
    signal_state_init(&echo);
    install_signal(runtime, &echo);
    CHECK_OK(qjsi_eval(
        runtime,
        "const asyncWorker = new Worker('async-echo.js');"
        "asyncWorker.onmessage = e => nativeSignal(e.data.answer);"
        "asyncWorker.postMessage({ value: 21 });",
        "worker-async-echo.js",
        NULL));
    signal_state_pump(runtime, &echo);
    CHECK(echo.number == 42);
    signal_state_destroy(&echo);
}

static char *test_module_loader(
    qjsi_runtime_t *runtime,
    const char *module_name,
    size_t *out_length,
    void *user_data) {
    (void)runtime;
    (void)user_data;
    const char *source = NULL;
    if (strcmp(module_name, "lib.js") == 0 ||
        strcmp(module_name, "./lib.js") == 0) {
        source = "export function double(value) { return value * 2; }";
    } else if (strcmp(module_name, "echo.js") == 0 ||
               strcmp(module_name, "./echo.js") == 0) {
        source =
            "import { double } from './lib.js';"
            "onmessage = e => postMessage({ answer: double(e.data.value) });";
    } else if (strcmp(module_name, "dynamic-lib.js") == 0 ||
               strcmp(module_name, "./dynamic-lib.js") == 0) {
        source = "export const answer = 42;";
    }
    if (source == NULL) {
        return NULL;
    }
    if (out_length != NULL) {
        *out_length = strlen(source);
    }
    return strdup(source);
}

static void test_modules(qjsi_runtime_t *runtime) {
    qjsi_value_t *value = NULL;
    CHECK_OK(qjsi_eval_module(
        runtime,
        "import { double } from './lib.js';"
        "export default double(21);",
        "main.js",
        true,
        &value));
    CHECK(value != NULL);
    qjsi_value_release(value);

    signal_state_t state;
    signal_state_init(&state);
    install_signal(runtime, &state);

    CHECK_OK(qjsi_eval_module(
        runtime,
        "const mod = await import('./dynamic-lib.js');"
        "nativeSignal(mod.answer);",
        "dynamic-main.js",
        true,
        NULL));
    signal_state_pump(runtime, &state);
    CHECK(state.number == 42);
    signal_state_destroy(&state);
}

static void test_module_workers(qjsi_runtime_t *runtime) {
    signal_state_t state;
    signal_state_init(&state);
    install_signal(runtime, &state);

    CHECK_OK(qjsi_eval_module(
        runtime,
        "const worker = new Worker('./echo.js');"
        "worker.onmessage = e => nativeSignal(e.data.answer);"
        "worker.postMessage({ value: 21 });",
        "module-workers.js",
        true,
        NULL));
    signal_state_pump(runtime, &state);
    CHECK(state.number == 42);
    signal_state_destroy(&state);
}

static void test_await_drains_worker_messages(qjsi_runtime_t *runtime) {
    signal_state_t state;
    signal_state_init(&state);
    install_signal(runtime, &state);

    /*
     * Worker replies must be delivered during top-level await, not only after
     * the module finishes. nativeSignal(null) would leave state.number at 0.
     */
    CHECK_OK(qjsi_eval_module(
        runtime,
        "const worker = new Worker('./echo.js');\n"
        "let answer = null;\n"
        "worker.onmessage = e => { answer = e.data.answer; };\n"
        "worker.postMessage({ value: 21 });\n"
        "await new Promise(r => setTimeout(r, 100));\n"
        "nativeSignal(answer);\n",
        "await-worker.js",
        true,
        NULL));
    CHECK(state.called);
    CHECK(state.number == 42);
    signal_state_destroy(&state);
}

typedef struct wrong_thread_state {
    qjsi_runtime_t *runtime;
    qjsi_status_t status;
} wrong_thread_state_t;

static void *call_from_wrong_thread(void *opaque) {
    wrong_thread_state_t *state = opaque;
    state->status = qjsi_eval(
        state->runtime, "1", "wrong-thread.js", NULL);
    return NULL;
}

static void test_wrong_thread(qjsi_runtime_t *runtime) {
    wrong_thread_state_t state = {.runtime = runtime};
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, call_from_wrong_thread, &state) == 0);
    CHECK(pthread_join(thread, NULL) == 0);
    CHECK(state.status == QJSI_ERROR_WRONG_THREAD);
}

static qjsi_status_t testmod_populate(
    qjsi_runtime_t *runtime,
    qjsi_value_t *exports,
    void *user_data) {
    (void)user_data;
    qjsi_value_t *answer = NULL;
    CHECK_OK(qjsi_new_number(runtime, 7, &answer));
    CHECK_OK(qjsi_set_property(exports, "value", answer));
    qjsi_value_release(answer);
    qjsi_value_t *tag = NULL;
    CHECK_OK(qjsi_new_string(runtime, "testmod", &tag));
    CHECK_OK(qjsi_set_property(exports, "tag", tag));
    qjsi_value_release(tag);
    return QJSI_OK;
}

static const char wrap_native_module_js[] =
    "function wrapNativeModule(internals) {\n"
    "  var exports = {};\n"
    "  var reserved = { export: true, emit: true, addListener: true, removeListener: true };\n"
    "  for (var key in internals) {\n"
    "    if (Object.prototype.hasOwnProperty.call(internals, key) && key.indexOf('__') !== 0) {\n"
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
    "    if (Object.prototype.hasOwnProperty.call(reserved, name) || name.indexOf('__') === 0) {\n"
    "      throw new TypeError('reserved export name');\n"
    "    }\n"
    "    internals.__exportJs(name, fn);\n"
    "  };\n"
    "  return exports;\n"
    "}\n";

static void test_console(qjsi_runtime_t *runtime) {
    qjsi_value_t *no_global = NULL;
    CHECK_OK(qjsi_eval(
        runtime,
        "typeof globalThis.console === 'undefined'",
        "console-no-global.js",
        &no_global));
    bool missing = false;
    CHECK_OK(qjsi_to_bool(no_global, &missing));
    CHECK(missing);
    qjsi_value_release(no_global);

    qjsi_value_t *shape = NULL;
    CHECK_OK(qjsi_eval(
        runtime,
        "const c = loadNativeModule('console');"
        "typeof c.write === 'function' &&"
        " c === loadNativeModule('console')",
        "console-shape.js",
        &shape));
    bool ok = false;
    CHECK_OK(qjsi_to_bool(shape, &ok));
    CHECK(ok);
    qjsi_value_release(shape);

    qjsi_value_t *loaded = NULL;
    CHECK_OK(qjsi_runtime_load_native_module(runtime, "console", &loaded));
    CHECK(qjsi_value_type(loaded) == QJSI_TYPE_OBJECT);
    qjsi_value_t *write = NULL;
    CHECK_OK(qjsi_get_property(loaded, "write", &write));
    CHECK(qjsi_value_type(write) == QJSI_TYPE_FUNCTION);
    qjsi_value_release(write);
    qjsi_value_release(loaded);

    CHECK_OK(qjsi_eval(
        runtime,
        "loadNativeModule('console').write(1, 'console-write-ok')",
        "console-write.js",
        NULL));
}

static void test_native_modules(qjsi_runtime_t *runtime) {
    qjsi_native_module_def_t def = {
        .name = "testmod",
        .populate = testmod_populate,
    };
    CHECK_OK(qjsi_runtime_register_native_module(runtime, &def));

    qjsi_value_t *first = NULL;
    CHECK_OK(qjsi_eval(
        runtime,
        "loadNativeModule('testmod')",
        "native-module-load.js",
        &first));
    CHECK(qjsi_value_type(first) == QJSI_TYPE_OBJECT);

    qjsi_value_t *value = NULL;
    CHECK_OK(qjsi_get_property(first, "value", &value));
    double number = 0;
    CHECK_OK(qjsi_to_number(value, &number));
    CHECK(number == 7);
    qjsi_value_release(value);

    qjsi_value_t *same = NULL;
    CHECK_OK(qjsi_eval(
        runtime,
        "const a = loadNativeModule('testmod');"
        "const b = loadNativeModule('testmod');"
        "a === b",
        "native-module-cache.js",
        &same));
    bool identical = false;
    CHECK_OK(qjsi_to_bool(same, &identical));
    CHECK(identical);
    qjsi_value_release(same);
    qjsi_value_release(first);

    CHECK(qjsi_eval(
        runtime,
        "loadNativeModule('missing')",
        "native-module-missing.js",
        NULL) == QJSI_ERROR_JS_EXCEPTION);

    qjsi_value_t *no_global = NULL;
    CHECK_OK(qjsi_eval(
        runtime,
        "typeof globalThis.testmod === 'undefined'",
        "native-module-no-global.js",
        &no_global));
    bool missing_global = false;
    CHECK_OK(qjsi_to_bool(no_global, &missing_global));
    CHECK(missing_global);
    qjsi_value_release(no_global);
}

static void test_native_modules_worker(qjsi_runtime_t *runtime) {
    qjsi_native_module_def_t def = {
        .name = "testmod",
        .populate = testmod_populate,
    };
    CHECK_OK(qjsi_runtime_register_native_module(runtime, &def));

    signal_state_t loaded;
    signal_state_init(&loaded);
    install_signal(runtime, &loaded);
    CHECK_OK(qjsi_eval(
        runtime,
        "const worker = new Worker('native-module-worker.js');"
        "worker.onmessage = e => nativeSignal(e.data);",
        "native-module-worker-parent.js",
        NULL));
    signal_state_pump(runtime, &loaded);
    CHECK(loaded.number == 7);
    signal_state_destroy(&loaded);
}

static qjsi_value_t *bridge_log_callback(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)runtime;
    (void)this_value;
    signal_state_t *state = user_data;
    pthread_mutex_lock(&state->mutex);
    state->called = true;
    state->calls++;
    if (argc > 0) {
        free(state->string);
        state->string = NULL;
        CHECK_OK(qjsi_to_string(argv[0], &state->string, NULL));
    }
    pthread_cond_signal(&state->condition);
    pthread_mutex_unlock(&state->mutex);
    return NULL;
}

static void bridge_async_load(
    qjsi_runtime_t *runtime,
    qjsi_native_module_t *module,
    size_t argc,
    qjsi_value_t *const *argv,
    qjsi_native_deferred_t *deferred,
    void *user_data) {
    (void)module;
    (void)user_data;
    const char *path = "";
    char *owned = NULL;
    if (argc > 0) {
        CHECK_OK(qjsi_to_string(argv[0], &owned, NULL));
        path = owned;
    }
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "loaded:%s", path);
    qjsi_string_free(owned);
    qjsi_value_t *value = NULL;
    CHECK_OK(qjsi_new_string(runtime, buffer, &value));
    CHECK_OK(qjsi_native_deferred_resolve(deferred, value));
    qjsi_value_release(value);
}

static void bridge_on_tap(
    qjsi_runtime_t *runtime,
    qjsi_native_module_t *module,
    const char *event,
    qjsi_value_t *payload,
    void *user_data) {
    (void)runtime;
    (void)module;
    CHECK(strcmp(event, "tap") == 0);
    signal_state_t *state = user_data;
    pthread_mutex_lock(&state->mutex);
    state->called = true;
    state->calls++;
    free(state->string);
    state->string = NULL;
    if (payload != NULL) {
        CHECK_OK(qjsi_to_string(payload, &state->string, NULL));
    }
    pthread_cond_signal(&state->condition);
    pthread_mutex_unlock(&state->mutex);
}

typedef struct bridge_async_result_state {
    signal_state_t signal;
    qjsi_value_t *value;
    char *error;
} bridge_async_result_state_t;

static void bridge_async_result(
    qjsi_runtime_t *runtime,
    qjsi_native_module_t *module,
    qjsi_value_t *value,
    const char *error,
    void *user_data) {
    (void)runtime;
    (void)module;
    bridge_async_result_state_t *state = user_data;
    pthread_mutex_lock(&state->signal.mutex);
    state->signal.called = true;
    state->value = value;
    state->error = error == NULL ? NULL : strdup(error);
    pthread_cond_signal(&state->signal.condition);
    pthread_mutex_unlock(&state->signal.mutex);
}

static void test_native_module_bridge(qjsi_runtime_t *runtime, bool pump) {
    qjsi_native_module_t *module = NULL;
    CHECK_OK(qjsi_native_module_create(runtime, "sample", &module));

    qjsi_value_t *platform = NULL;
    CHECK_OK(qjsi_new_string(runtime, "test", &platform));
    CHECK_OK(qjsi_native_module_export_value(module, "platform", platform));
    qjsi_value_release(platform);

    signal_state_t log_state;
    signal_state_init(&log_state);
    CHECK_OK(qjsi_native_module_export_function(
        module, "log", 1, bridge_log_callback, &log_state, NULL));
    CHECK_OK(qjsi_native_module_export_async(
        module, "load", 1, bridge_async_load, NULL, NULL));

    signal_state_t tap_state;
    signal_state_init(&tap_state);
    CHECK_OK(qjsi_native_module_on(module, "tap", bridge_on_tap, &tap_state, NULL));

    CHECK(qjsi_native_module_export_function(
        module, "emit", 0, bridge_log_callback, &log_state, NULL) ==
        QJSI_ERROR_INVALID_ARGUMENT);

    qjsi_value_t *shape = NULL;
    CHECK_OK(qjsi_eval(runtime, wrap_native_module_js, "wrap-helper.js", NULL));
    CHECK_OK(qjsi_eval(
        runtime,
        "const sample = wrapNativeModule(loadNativeModule('sample'));"
        "globalThis.__sample = sample;"
        "sample.platform === 'test' &&"
        " typeof sample.log === 'function' &&"
        " typeof sample.load === 'function' &&"
        " typeof sample.export === 'function' &&"
        " typeof sample.emit === 'function' &&"
        " typeof sample.addListener === 'function'",
        "bridge-shape.js",
        &shape));
    bool ok = false;
    CHECK_OK(qjsi_to_bool(shape, &ok));
    CHECK(ok);
    qjsi_value_release(shape);

    CHECK_OK(qjsi_eval(runtime, "__sample.log('hello')", "bridge-log.js", NULL));
    CHECK(log_state.called);
    CHECK(strcmp(log_state.string, "hello") == 0);

    signal_state_t async_done;
    signal_state_init(&async_done);
    install_signal(runtime, &async_done);
    CHECK_OK(qjsi_eval(
        runtime,
        "__sample.load('x').then(v => nativeSignal(v));",
        "bridge-async.js",
        NULL));
    if (pump) {
        signal_state_pump(runtime, &async_done);
    } else {
        signal_state_wait(&async_done, "bridge async load");
    }
    CHECK(strcmp(async_done.string, "loaded:x") == 0);
    signal_state_destroy(&async_done);

    CHECK_OK(qjsi_eval(
        runtime,
        "__sample.export('validate', n => n > 0);"
        "__sample.export('fetchExtra', async () => 'extra');"
        "__sample.emit('tap', 'pressed');",
        "bridge-js-export.js",
        NULL));
    CHECK(tap_state.called);
    CHECK(strcmp(tap_state.string, "pressed") == 0);

    qjsi_value_t *arg = NULL;
    CHECK_OK(qjsi_new_number(runtime, 3, &arg));
    qjsi_value_t *validated = NULL;
    CHECK_OK(qjsi_native_module_call(module, "validate", 1, &arg, &validated));
    bool valid = false;
    CHECK_OK(qjsi_to_bool(validated, &valid));
    CHECK(valid);
    qjsi_value_release(validated);
    qjsi_value_release(arg);

    bridge_async_result_state_t async_result;
    memset(&async_result, 0, sizeof(async_result));
    signal_state_init(&async_result.signal);
    CHECK_OK(qjsi_native_module_call_async(
        module, "fetchExtra", 0, NULL, bridge_async_result, &async_result));
    if (pump) {
        signal_state_pump(runtime, &async_result.signal);
    } else {
        signal_state_wait(&async_result.signal, "bridge call_async");
    }
    CHECK(async_result.error == NULL);
    CHECK(async_result.value != NULL);
    char *extra = NULL;
    CHECK_OK(qjsi_to_string(async_result.value, &extra, NULL));
    CHECK(strcmp(extra, "extra") == 0);
    qjsi_string_free(extra);
    qjsi_value_release(async_result.value);
    free(async_result.error);
    signal_state_destroy(&async_result.signal);

    signal_state_t progress;
    signal_state_init(&progress);
    install_signal(runtime, &progress);
    CHECK_OK(qjsi_eval(
        runtime,
        "let seen = null;"
        "function onProgress(value) { seen = value; nativeSignal(value); }"
        "__sample.addListener('progress', onProgress);"
        "globalThis.__onProgress = onProgress;",
        "bridge-listen.js",
        NULL));
    qjsi_value_t *payload = NULL;
    CHECK_OK(qjsi_new_number(runtime, 0.5, &payload));
    CHECK_OK(qjsi_native_module_emit(module, "progress", payload));
    qjsi_value_release(payload);
    if (pump) {
        signal_state_pump(runtime, &progress);
    } else {
        signal_state_wait(&progress, "bridge emit progress");
    }
    CHECK(progress.number == 0.5);

    CHECK_OK(qjsi_eval(
        runtime,
        "__sample.removeListener('progress', __onProgress);",
        "bridge-unlisten.js",
        NULL));
    progress.called = false;
    progress.number = 0;
    CHECK_OK(qjsi_new_number(runtime, 0.9, &payload));
    CHECK_OK(qjsi_native_module_emit(module, "progress", payload));
    qjsi_value_release(payload);
    if (pump) {
        CHECK_OK(qjsi_runtime_pump(runtime));
    } else {
        struct timespec pause = {.tv_nsec = 20 * 1000 * 1000};
        nanosleep(&pause, NULL);
    }
    CHECK(!progress.called);
    signal_state_destroy(&progress);

    qjsi_value_t *late = NULL;
    CHECK_OK(qjsi_new_string(runtime, "nope", &late));
    CHECK(qjsi_native_module_export_value(module, "late", late) ==
        QJSI_ERROR_INVALID_ARGUMENT);
    qjsi_value_release(late);

    qjsi_native_module_release(module);
    signal_state_destroy(&log_state);
    signal_state_destroy(&tap_state);
}

static void test_native_module_bridge_worker(qjsi_runtime_t *runtime) {
    qjsi_native_module_t *module = NULL;
    CHECK_OK(qjsi_native_module_create(runtime, "bridge", &module));
    qjsi_value_t *answer = NULL;
    CHECK_OK(qjsi_new_number(runtime, 11, &answer));
    CHECK_OK(qjsi_native_module_export_value(module, "answer", answer));
    qjsi_value_release(answer);

    signal_state_t loaded;
    signal_state_init(&loaded);
    install_signal(runtime, &loaded);
    CHECK_OK(qjsi_eval(
        runtime,
        "const bridgeWorker = new Worker('bridge-module-worker.js');"
        "bridgeWorker.onmessage = e => nativeSignal(e.data);",
        "bridge-module-worker-parent.js",
        NULL));
    signal_state_pump(runtime, &loaded);
    CHECK(loaded.number == 11);
    signal_state_destroy(&loaded);
    qjsi_native_module_release(module);
}

int main(void) {
    CHECK(strcmp(qjsi_version_string(), "0.1.0") == 0);
    qjsi_runtime_t *runtime = NULL;
    qjsi_runtime_config_t config = {
        .memory_limit_bytes = 32 * 1024 * 1024,
        .max_stack_bytes = 1024 * 1024,
        .on_unhandled_exception = report_unhandled_exception,
        .resolve_worker_script = worker_script_resolver,
    };
    CHECK_OK(qjsi_runtime_create(&config, &runtime));
    CHECK(qjsi_runtime_is_js_thread(runtime));
    CHECK_OK(qjsi_native_modules_install(runtime));
    CHECK_OK(qjsi_console_install(runtime));
    test_eval_and_values(runtime);
    test_host_function(runtime);
    test_host_object(runtime);
    test_console(runtime);
    test_native_modules(runtime);
    test_native_module_bridge(runtime, true);
    test_event_loop(runtime, true);
    test_post(runtime, true);
    test_wrong_thread(runtime);
    qjsi_runtime_destroy(runtime);

    config.threading_mode = QJSI_THREADING_DEDICATED;
    config.resolve_worker_script = NULL;
    CHECK_OK(qjsi_runtime_create(&config, &runtime));
    CHECK(!qjsi_runtime_is_js_thread(runtime));
    CHECK_OK(qjsi_native_modules_install(runtime));
    CHECK_OK(qjsi_console_install(runtime));
    test_eval_and_values(runtime);
    test_console(runtime);
    test_native_modules(runtime);
    test_native_module_bridge(runtime, false);
    test_post(runtime, false);
    test_event_loop(runtime, false);
    qjsi_runtime_destroy(runtime);

    config.threading_mode = QJSI_THREADING_CURRENT;
    config.resolve_worker_script = worker_script_resolver;
    CHECK_OK(qjsi_runtime_create(&config, &runtime));
    CHECK_OK(qjsi_native_modules_install(runtime));
    CHECK_OK(qjsi_console_install(runtime));
    test_workers(runtime);
    test_native_modules_worker(runtime);
    test_native_module_bridge_worker(runtime);
    qjsi_runtime_destroy(runtime);

    config.resolve_worker_script = async_worker_script_resolver;
    CHECK_OK(qjsi_runtime_create(&config, &runtime));
    CHECK_OK(qjsi_native_modules_install(runtime));
    CHECK_OK(qjsi_console_install(runtime));
    test_async_workers(runtime);
    qjsi_runtime_destroy(runtime);

    config.resolve_worker_script = NULL;
    config.load_module = test_module_loader;
    CHECK_OK(qjsi_runtime_create(&config, &runtime));
    CHECK_OK(qjsi_native_modules_install(runtime));
    CHECK_OK(qjsi_console_install(runtime));
    test_modules(runtime);
    test_module_workers(runtime);
    test_await_drains_worker_messages(runtime);
    qjsi_runtime_destroy(runtime);

    for (int index = 0; index < 10; index++) {
        CHECK_OK(qjsi_runtime_create(NULL, &runtime));
        CHECK_OK(qjsi_eval(runtime, "void 0", "repeat.js", NULL));
        qjsi_runtime_destroy(runtime);
    }
    puts("qjsi_tests: all tests passed");
    return 0;
}
