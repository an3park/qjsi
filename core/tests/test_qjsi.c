#include "qjsi/qjsi.h"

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

static void signal_state_wait(signal_state_t *state) {
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 2;
    pthread_mutex_lock(&state->mutex);
    while (!state->called) {
        CHECK(pthread_cond_timedwait(
            &state->condition, &state->mutex, &deadline) == 0);
    }
    pthread_mutex_unlock(&state->mutex);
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

static void test_event_loop(qjsi_runtime_t *runtime) {
    signal_state_t timer;
    signal_state_init(&timer);
    install_signal(runtime, &timer);
    CHECK_OK(qjsi_eval(
        runtime, "setTimeout(() => nativeSignal(42), 10)", "timer.js", NULL));
    signal_state_wait(&timer);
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
    signal_state_wait(&ordering);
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
    signal_state_wait(&interval);
    struct timespec pause = {.tv_nsec = 20 * 1000 * 1000};
    nanosleep(&pause, NULL);
    pthread_mutex_lock(&interval.mutex);
    CHECK(interval.calls == 1);
    pthread_mutex_unlock(&interval.mutex);
    signal_state_destroy(&interval);
}

static void test_post(qjsi_runtime_t *runtime) {
    signal_state_t state;
    signal_state_init(&state);
    CHECK_OK(qjsi_runtime_post(runtime, posted_task, &state));
    signal_state_wait(&state);
    CHECK(state.on_js_thread);
    signal_state_destroy(&state);
}

static void test_modules(qjsi_runtime_t *runtime) {
    qjsi_value_t *namespace = NULL;
    CHECK_OK(qjsi_eval_module(
        runtime,
        "export const value = 21 * 2;\n"
        "export default value + 1;\n",
        "main.js",
        &namespace));
    CHECK(qjsi_value_type(namespace) == QJSI_TYPE_OBJECT);

    qjsi_value_t *value = NULL;
    CHECK_OK(qjsi_get_property(namespace, "value", &value));
    double number = 0;
    CHECK_OK(qjsi_to_number(value, &number));
    CHECK(number == 42);
    qjsi_value_release(value);

    CHECK_OK(qjsi_get_property(namespace, "default", &value));
    CHECK_OK(qjsi_to_number(value, &number));
    CHECK(number == 43);
    qjsi_value_release(value);
    qjsi_value_release(namespace);

    CHECK_OK(qjsi_eval_module(
        runtime,
        "export const url = import.meta.url;\n"
        "export const main = import.meta.main;\n",
        "meta.js",
        &namespace));
    CHECK_OK(qjsi_get_property(namespace, "url", &value));
    char *url = NULL;
    CHECK_OK(qjsi_to_string(value, &url, NULL));
    CHECK(strcmp(url, "file://meta.js") == 0);
    qjsi_string_free(url);
    qjsi_value_release(value);
    CHECK_OK(qjsi_get_property(namespace, "main", &value));
    bool is_main = false;
    CHECK_OK(qjsi_to_bool(value, &is_main));
    CHECK(is_main);
    qjsi_value_release(value);
    qjsi_value_release(namespace);

    CHECK_OK(qjsi_eval_module(
        runtime,
        "const delayed = await new Promise((resolve) => {"
        "  setTimeout(() => resolve(9), 5);"
        "});\n"
        "export default delayed * 3;\n",
        "await.js",
        &namespace));
    CHECK_OK(qjsi_get_property(namespace, "default", &value));
    CHECK_OK(qjsi_to_number(value, &number));
    CHECK(number == 27);
    qjsi_value_release(value);
    qjsi_value_release(namespace);
}

typedef struct memory_module_entry {
    const char *name;
    const char *source;
} memory_module_entry_t;

typedef struct memory_module_loader {
    const memory_module_entry_t *entries;
    size_t count;
    int finalize_calls;
} memory_module_loader_t;

static qjsi_status_t memory_module_load(
    qjsi_runtime_t *runtime,
    const char *module_name,
    char **out_source,
    size_t *out_length,
    void *user_data) {
    (void)runtime;
    memory_module_loader_t *loader = user_data;
    for (size_t index = 0; index < loader->count; index++) {
        if (strcmp(loader->entries[index].name, module_name) == 0) {
            *out_source = strdup(loader->entries[index].source);
            if (*out_source == NULL) {
                return QJSI_ERROR_OUT_OF_MEMORY;
            }
            *out_length = strlen(*out_source);
            return QJSI_OK;
        }
    }
    return QJSI_ERROR_INVALID_ARGUMENT;
}

static void memory_module_finalize(void *user_data) {
    memory_module_loader_t *loader = user_data;
    loader->finalize_calls++;
}

static void test_module_loader(qjsi_runtime_t *runtime) {
    static const memory_module_entry_t entries[] = {
        {
            .name = "math.js",
            .source = "export const answer = 40;\nexport function add(a, b) { return a + b; }\n",
        },
        {
            .name = "app.js",
            .source =
                "import { answer, add } from 'math.js';\n"
                "export default add(answer, 2);\n"
                "export const fromMeta = import.meta.url;\n",
        },
    };
    memory_module_loader_t loader = {
        .entries = entries,
        .count = sizeof(entries) / sizeof(entries[0]),
    };
    qjsi_module_loader_t callbacks = {
        .load = memory_module_load,
        .user_data = &loader,
        .finalize = memory_module_finalize,
    };
    CHECK_OK(qjsi_runtime_set_module_loader(runtime, &callbacks));

    qjsi_value_t *namespace = NULL;
    CHECK_OK(qjsi_import_module(runtime, "app.js", &namespace));
    qjsi_value_t *value = NULL;
    CHECK_OK(qjsi_get_property(namespace, "default", &value));
    double number = 0;
    CHECK_OK(qjsi_to_number(value, &number));
    CHECK(number == 42);
    qjsi_value_release(value);
    qjsi_value_release(namespace);

    CHECK_OK(qjsi_eval_module(
        runtime,
        "import { answer } from 'math.js';\n"
        "export default answer + 3;\n",
        "entry.js",
        &namespace));
    CHECK_OK(qjsi_get_property(namespace, "default", &value));
    CHECK_OK(qjsi_to_number(value, &number));
    CHECK(number == 43);
    qjsi_value_release(value);
    qjsi_value_release(namespace);

    signal_state_t dynamic;
    signal_state_init(&dynamic);
    install_signal(runtime, &dynamic);
    CHECK_OK(qjsi_eval(
        runtime,
        "import('math.js').then((mod) => nativeSignal(mod.answer + 2));",
        "dynamic.js",
        NULL));
    signal_state_wait(&dynamic);
    CHECK(dynamic.number == 42);
    signal_state_destroy(&dynamic);

    CHECK_OK(qjsi_runtime_set_module_loader(runtime, NULL));
    CHECK(loader.finalize_calls == 1);
    CHECK(qjsi_import_module(runtime, "app.js", NULL) == QJSI_ERROR_JS_EXCEPTION);
}

int main(void) {
    CHECK(strcmp(qjsi_version_string(), "0.1.0") == 0);
    qjsi_runtime_t *runtime = NULL;
    qjsi_runtime_config_t config = {
        .memory_limit_bytes = 32 * 1024 * 1024,
        .max_stack_bytes = 1024 * 1024,
    };
    CHECK_OK(qjsi_runtime_create(&config, &runtime));
    CHECK(!qjsi_runtime_is_js_thread(runtime));
    test_eval_and_values(runtime);
    test_host_function(runtime);
    test_host_object(runtime);
    test_event_loop(runtime);
    test_post(runtime);
    test_modules(runtime);
    test_module_loader(runtime);
    qjsi_runtime_destroy(runtime);

    for (int index = 0; index < 10; index++) {
        CHECK_OK(qjsi_runtime_create(NULL, &runtime));
        CHECK_OK(qjsi_eval(runtime, "void 0", "repeat.js", NULL));
        qjsi_runtime_destroy(runtime);
    }
    puts("qjsi_tests: all tests passed");
    return 0;
}
