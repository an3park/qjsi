# C API guide

Include `qjsi/qjsi.h` and link the QJSI archive. The API is C11-compatible and
can also be included from C++ through its `extern "C"` declarations.

## Runtime and evaluation

```c
qjsi_runtime_t *runtime = NULL;
qjsi_runtime_config_t config = {
    .memory_limit_bytes = 32 * 1024 * 1024,
    .max_stack_bytes = 1024 * 1024,
    .threading_mode = QJSI_THREADING_CURRENT,
};
qjsi_status_t status = qjsi_runtime_create(&config, &runtime);

qjsi_value_t *result = NULL;
status = qjsi_eval(runtime, "6 * 7", "example.js", &result);
double number = 0;
qjsi_to_number(result, &number);
qjsi_value_release(result);
qjsi_runtime_destroy(runtime);
```

Current-thread mode is the default. Its owner must call `qjsi_runtime_pump`
when `on_wake` requests immediate work or a timer deadline. Calls from another
thread return `QJSI_ERROR_WRONG_THREAD`; use `qjsi_runtime_post` for
cross-thread work. Dedicated mode owns a pthread and pumps itself.

When evaluation fails, the status is `QJSI_ERROR_JS_EXCEPTION` and
`qjsi_last_exception(runtime)` describes the most recent exception. The
returned pointer remains owned by the runtime and is replaced by the next
exception.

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

## Workers

Set `resolve_worker_script` in `qjsi_runtime_config_t` to enable
`new Worker("name.js")`. The constructor returns the Worker object immediately.
The resolver must call `qjsi_worker_script_request_resolve` or
`qjsi_worker_script_request_reject` exactly once, either synchronously or later
from any thread. Resolved source is classic UTF-8 script text copied by QJSI.
Rejection and script evaluation failures are delivered to `Worker.onerror`.
Messages posted before the script resolves are queued until the worker starts.

Worker instances expose `postMessage`, `onmessage`, `onerror`, and `terminate`.
Worker globals expose `self`, `postMessage`, `onmessage`, and `close`. Workers
may create nested workers and inherit the resolver, memory limits, and
`max_workers` setting.

Messages are cloned through the supported JSON-shaped subset: null, booleans,
finite numbers, strings, arrays, and plain objects. Functions, symbols,
bigints, special objects, `undefined`, and cyclic graphs throw a JavaScript
exception. Transfer lists, shared memory, module workers, `importScripts`,
networking, and filesystem loading are not provided.

## Native modules

`console` and `print` are always installed. Privileged bindings are injected as
`__qjsi_internals`, a short bootstrap script publishes the public API, then
`__qjsi_internals` is deleted.

External modules are registered per runtime and loaded from JavaScript:

```c
static qjsi_status_t populate(
    qjsi_runtime_t *runtime,
    qjsi_value_t *internals,
    void *user_data) {
    (void)user_data;
    qjsi_value_t *fn = NULL;
    /* attach privileged host functions to internals */
    qjsi_set_property(internals, "readFile", fn);
    qjsi_value_release(fn);
    return QJSI_OK;
}

static const char bootstrap[] =
    "(function (internals) {\n"
    "  return { readFile: (path) => internals.readFile(path) };\n"
    "})(__qjsi_internals);\n";

qjsi_native_module_def_t def = {
    .name = "fs",
    .populate_internals = populate,
    .bootstrap_js = bootstrap,
};
qjsi_runtime_register_native_module(runtime, &def);
```

```js
const fs = loadNativeModule('fs'); // exports object, not a global
loadNativeModule('fs') === fs;     // cached
```

`loadNativeModule` throws if the name is unregistered. Replacing a registration
drops the cached exports for that name. Worker runtimes inherit registrations
from their parent.

## Lifecycle rules

- Release every value before `qjsi_runtime_destroy`.
- Do not race destruction with another QJSI call.
- Create, synchronously use, and destroy current-thread runtimes on their owner.
- Dedicated runtimes may request `close` internally but are joined by a parent
  or non-owner thread.
- Keep callback user data alive until its finalizer runs.
- Root host callbacks in the mobile wrappers already run on the UI thread.
