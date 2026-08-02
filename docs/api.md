# C API guide

Include `qjsi/qjsi.h` and link the QJSI archive. The API is C11-compatible and
can also be included from C++ through its `extern "C"` declarations.

## Runtime and evaluation

```c
qjsi_runtime_t *runtime = NULL;
qjsi_runtime_config_t config = {
    .memory_limit_bytes = 32 * 1024 * 1024,
    .max_stack_bytes = 1024 * 1024,
};
qjsi_status_t status = qjsi_runtime_create(&config, &runtime);

qjsi_value_t *result = NULL;
status = qjsi_eval(runtime, "6 * 7", "example.js", &result);
double number = 0;
qjsi_to_number(result, &number);
qjsi_value_release(result);
qjsi_runtime_destroy(runtime);
```

When evaluation fails, the status is `QJSI_ERROR_JS_EXCEPTION` and
`qjsi_last_exception(runtime)` describes the most recent exception. The
returned pointer remains owned by the runtime and is replaced by the next
exception.

## ES modules

Install a loader before importing dependencies. The load callback returns a
newly allocated UTF-8 source buffer that QJSI frees with `free()`.

```c
static qjsi_status_t load_module(
    qjsi_runtime_t *runtime,
    const char *module_name,
    char **out_source,
    size_t *out_length,
    void *user_data) {
    (void)runtime;
    (void)user_data;
    if (strcmp(module_name, "math.js") != 0) {
        return QJSI_ERROR_INVALID_ARGUMENT;
    }
    *out_source = strdup("export const answer = 40;\n");
    if (*out_source == NULL) {
        return QJSI_ERROR_OUT_OF_MEMORY;
    }
    *out_length = strlen(*out_source);
    return QJSI_OK;
}

qjsi_module_loader_t loader = { .load = load_module };
qjsi_runtime_set_module_loader(runtime, &loader);

qjsi_value_t *ns = NULL;
qjsi_eval_module(
    runtime,
    "import { answer } from 'math.js';\n"
    "export default answer + 2;\n",
    "main.js",
    &ns);
/* ns is the module namespace; read exports with qjsi_get_property */
qjsi_value_release(ns);
```

`qjsi_eval_module` compiles and evaluates module source, awaits top-level
evaluation (including top-level await that resolves through the event loop),
and returns the module namespace. `qjsi_import_module` loads a module by
specifier through the installed loader. Dynamic `import()` from classic scripts
also uses that loader. Pass `NULL` to `qjsi_runtime_set_module_loader` to clear
it and run its optional finalizer.

## Values

Constructors and operations return owned `qjsi_value_t` references. Values
belong to exactly one runtime and cannot be passed to another runtime.
`qjsi_to_string` allocates UTF-8 memory that must be released with
`qjsi_string_free`.

Property setters and global setters duplicate their input; the caller retains
ownership of its value. `qjsi_call` borrows its function, receiver, and
arguments and optionally returns one owned result.

## Host functions

```c
static qjsi_value_t *native_answer(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    (void)argc;
    (void)argv;
    (void)user_data;
    qjsi_value_t *result = NULL;
    qjsi_new_number(runtime, 42, &result);
    return result; /* ownership transfers to QJSI */
}
```

Create it with `qjsi_new_host_function`, then expose it with
`qjsi_set_global` or `qjsi_set_property`. The optional finalizer owns cleanup
of `user_data`.

Host-object `get` callbacks follow the same return-ownership rule. Their `set`
callbacks receive a borrowed value and report whether the assignment was
accepted.

## Asynchronous native work

`qjsi_runtime_post` schedules a native callback without blocking the caller.
The callback runs on the JS thread and may safely evaluate code or manipulate
values. The embedder owns `user_data` and must keep it alive until the callback
runs.

## Lifecycle rules

- Release every value before `qjsi_runtime_destroy`.
- Do not race destruction with another QJSI call.
- Do not destroy a runtime from its JS thread.
- Keep callback user data alive until its finalizer runs.
- Dispatch UI work from host callbacks to the platform UI thread.
