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
`qjsi_runtime_has_pending_work` is true while timers, promise jobs, queued
tasks, or child Workers may still produce work.

When evaluation fails, the status is `QJSI_ERROR_JS_EXCEPTION` and
`qjsi_last_exception(runtime)` describes the most recent exception. The
returned pointer remains owned by the runtime and is replaced by the next
exception.

## ES modules

Set `load_module` in `qjsi_runtime_config_t` to enable `import`, dynamic
`import()`, and module Workers. The callback receives a normalized module name
and must return malloc'd UTF-8 source (freed by QJSI) or NULL on failure.

```c
static char *load_module(
    qjsi_runtime_t *runtime,
    const char *module_name,
    size_t *out_length,
    void *user_data) {
    (void)runtime;
    (void)user_data;
    /* read module_name from disk or an in-memory map */
    char *source = /* ... */;
    *out_length = strlen(source);
    return source;
}

qjsi_runtime_config_t config = {
    .load_module = load_module,
};
qjsi_eval_module(
    runtime,
    "import { answer } from './lib.js'; export default answer;",
    "main.js",
    true,
    &result);
```

`qjsi_eval` remains classic-script evaluation. `qjsi_eval_module` compiles as a
module, sets `import.meta.url` / `import.meta.main`, runs the module, and
drains top-level await. Relative specifiers use QuickJS's default normalizer
(join against the importing module path). Absolute paths and bare names are
passed through for the embedder to interpret.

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

Create it with `qjsi_new_host_function`. For embedder-facing APIs, expose host
functions through [native modules](native-modules.md)
(`qjsi_native_module_export_function` or `populate` + `qjsi_set_property` on the
exports object). Do not install ad-hoc globals for app features. The optional
finalizer owns cleanup of `user_data`.

Host-object `get` callbacks follow the same return-ownership rule. Their `set`
callbacks receive a borrowed value and report whether the assignment was
accepted.

## Asynchronous native work

`qjsi_runtime_post` schedules a native callback without blocking the caller.
The callback runs on the JS thread and may safely evaluate code or manipulate
values. The embedder owns `user_data` and must keep it alive until the callback
runs.

## Workers

`new Worker("name.js")` requires either `load_module` or
`resolve_worker_script`.

When `load_module` is set, the constructor loads the specifier as an ES module
(`JS_LoadModule`) relative to the calling script or module. Nested imports
inside the worker use the same loader. Failures are delivered to
`Worker.onerror`.

Otherwise set `resolve_worker_script` for classic-script workers. The
constructor returns the Worker object immediately. The resolver must call
`qjsi_worker_script_request_resolve` or `qjsi_worker_script_request_reject`
exactly once, either synchronously or later from any thread. Resolved source is
classic UTF-8 script text copied by QJSI. Messages posted before the script
resolves are queued until the worker starts.

Worker instances expose `postMessage`, `onmessage`, `onerror`, and `terminate`.
Worker globals expose `self`, `postMessage`, `onmessage`, and `close`. Workers
may create nested workers and inherit the loader/resolver, memory limits, and
`max_workers` setting.

Messages are cloned through the supported JSON-shaped subset: null, booleans,
finite numbers, strings, arrays, and plain objects. Functions, symbols,
bigints, special objects, `undefined`, and cyclic graphs throw a JavaScript
exception. Transfer lists, shared memory, `importScripts`, networking, and
built-in filesystem APIs are not provided; the CLI supplies filesystem loading
through `load_module`.

## Native modules

Native modules are C-only and optional. Call `qjsi_native_modules_install`
after create to install `globalThis.loadNativeModule` (does not load any `.js`).
The CLI also installs the console plugin via `qjsi_console_install`; other
embedders do the same if they want `loadNativeModule('console')`. Prefer the
high-level bidirectional API; see [Creating native modules](native-modules.md).

```c
qjsi_native_modules_install(runtime);
qjsi_native_module_t *module = NULL;
qjsi_native_module_create(runtime, "sample", &module);
qjsi_native_module_export_function(module, "log", 1, log_fn, NULL, NULL);
qjsi_native_module_release(module);
```

```js
import { loadNativeModule } from '../../modules/native-module/native-module.js';
const { log } = loadNativeModule('sample'); // raw cached exports, not a global
// For addListener / emit / export, use loadNativeModuleWrapped from the same file
```

Low-level registration uses `qjsi_runtime_register_native_module` with a
`populate` callback. Activate from C with `qjsi_runtime_load_native_module`.

## Lifecycle rules

- Release every value before `qjsi_runtime_destroy`.
- Do not race destruction with another QJSI call.
- Create, synchronously use, and destroy current-thread runtimes on their owner.
- Dedicated runtimes may request `close` internally but are joined by a parent
  or non-owner thread.
- Keep callback user data alive until its finalizer runs.
- Root host callbacks in the mobile wrappers already run on the UI thread.
