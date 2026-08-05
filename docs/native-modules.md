# Creating native modules

Embedders add native functionality through **native modules**. JavaScript loads
them with `loadNativeModule(name)`, which returns a cached exports object and
does not install globals.

## Recommended: bidirectional module API

Use `qjsi_native_module_create` for constants, sync/async functions both ways,
and events both ways. Swift and Kotlin wrap this C API thinly.

```c
qjsi_native_module_t *module = NULL;
qjsi_native_module_create(runtime, "sample", &module);

qjsi_value_t *platform = NULL;
qjsi_new_string(runtime, "linux", &platform);
qjsi_native_module_export_value(module, "platform", platform);
qjsi_value_release(platform);

qjsi_native_module_export_function(
    module, "log", 1, log_fn, NULL, NULL);
qjsi_native_module_export_async(
    module, "load", 1, load_fn, NULL, NULL);
qjsi_native_module_on(module, "tap", on_tap, NULL, NULL);

/* After JS has loaded the module: */
qjsi_native_module_emit(module, "progress", payload);
qjsi_native_module_call(module, "validate", argc, argv, &out);
qjsi_native_module_call_async(module, "fetch", 0, NULL, on_result, NULL);

qjsi_native_module_release(module);
```

```js
const sample = loadNativeModule('sample');
sample.platform;
sample.log('ready');
await sample.load('/x');

sample.export('validate', (n) => n > 0);
sample.export('fetch', async () => 'ok');

sample.addListener('progress', (p) => console.log(p));
sample.removeListener('progress', handler);
sample.emit('tap', { x: 1 });
```

| Capability | Native | JavaScript |
| --- | --- | --- |
| Constant → JS | `export_value` | `sample.platform` |
| Fn → JS (sync) | `export_function` | `sample.log(...)` |
| Fn → JS (async) | `export_async` + deferred | `await sample.load(...)` |
| Fn → native | `call` / `call_async` | `sample.export('name', fn)` |
| Event → JS | `emit` | `addListener` / `removeListener` |
| Event → native | `on` | `sample.emit(...)` |

Rules:

- Call `export_*` and `on` **before** the first `loadNativeModule` for that name.
- Reserved export names: `export`, `emit`, `addListener`, `removeListener`.
- `export_value` snapshots undefined/null/bool/number/string only.
- Async host exports become Promises; resolve or reject the deferred exactly once
  (any thread).
- `call_async` unwraps a returned Promise; the result callback owns a successful
  value.
- Re-creating the same name replaces the prior registration.
- Worker children inherit registrations and keep a separate exports cache.

Swift / Kotlin: `runtime.createNativeModule("sample")` then `export` / `on` /
`emit` / `call` — same semantics, no bootstrap logic in the wrappers.

## Advanced: custom bootstrap

For a custom JS wrapper around privileged host bindings, use
`qjsi_runtime_register_native_module` with your own bootstrap script. Internal
modules such as `console` use the same protocol.

| Kind | Who installs | How JS sees it |
| --- | --- | --- |
| Internal (core) | Auto on every runtime create | Globals (`console`) |
| High-level external | `qjsi_native_module_create` | `loadNativeModule('name')` |
| Custom external | `qjsi_runtime_register_native_module` | `loadNativeModule('name')` |

### Install protocol

Every install runs this sequence on the JS thread:

1. Build an object of privileged bindings.
2. Temporarily set `globalThis.__qjsi_internals` to that object.
3. Evaluate embedded classic script. The script is normally an IIFE that takes
   `__qjsi_internals` as its argument.
4. Delete `globalThis.__qjsi_internals`.

Internal bootstrap shape:

```js
(function (internals) {
  globalThis.console = {
    log: (...args) => internals.write(1, args.join(' ')),
  };
})(__qjsi_internals);
```

External bootstrap shape (completion value = exports):

```js
(function (internals) {
  return {
    readFile: (path) => internals.readFile(path),
  };
})(__qjsi_internals);
```

Do not leave `__qjsi_internals` on the global object. QJSI deletes it after
eval; keep bootstrap scripts free of a trailing `delete` so the completion
value stays the exports object for external modules.

### Creating a custom external module

#### 1. Implement privileged host functions

Host callbacks run on the JS thread. Ownership rules match the rest of QJSI:
returned values transfer to QJSI; release any values you create that you do not
return.

```c
static qjsi_value_t *fs_read_file(
    qjsi_runtime_t *runtime,
    qjsi_value_t *this_value,
    size_t argc,
    qjsi_value_t *const *argv,
    void *user_data) {
    (void)this_value;
    (void)user_data;
    if (argc < 1) {
        return NULL;
    }

    char *path = NULL;
    if (qjsi_to_string(argv[0], &path, NULL) != QJSI_OK) {
        return NULL;
    }

    const char *contents = "";
    qjsi_value_t *result = NULL;
    qjsi_status_t status = qjsi_new_string(runtime, contents, &result);
    qjsi_string_free(path);
    return status == QJSI_OK ? result : NULL;
}
```

#### 2. Populate `__qjsi_internals`

`populate_internals` receives an empty object. Attach host functions or other
values the bootstrap may call. It runs lazily on the first
`loadNativeModule(name)` for that runtime (and again after a re-registration).

```c
static qjsi_status_t fs_populate(
    qjsi_runtime_t *runtime,
    qjsi_value_t *internals,
    void *user_data) {
    (void)user_data;
    qjsi_value_t *read_file = NULL;
    qjsi_status_t status = qjsi_new_host_function(
        runtime, "readFile", 1, fs_read_file, NULL, NULL, &read_file);
    if (status != QJSI_OK) {
        return status;
    }
    status = qjsi_set_property(internals, "readFile", read_file);
    qjsi_value_release(read_file);
    return status;
}
```

`populate_internals` may be `NULL` when the bootstrap needs no native bindings.

#### 3. Embed the bootstrap script

Keep the source as a C string for now. The script’s **completion value must be
an object**; otherwise `loadNativeModule` throws a TypeError.

```c
static const char fs_bootstrap[] =
    "(function (internals) {\n"
    "  return {\n"
    "    readFile: function (path) {\n"
    "      return internals.readFile(path);\n"
    "    }\n"
    "  };\n"
    "})(__qjsi_internals);\n";
```

#### 4. Register on the runtime

```c
qjsi_native_module_def_t def = {
    .name = "fs",
    .populate_internals = fs_populate,
    .bootstrap_js = fs_bootstrap,
    .user_data = NULL,
    .finalize = NULL,
};
qjsi_status_t status = qjsi_runtime_register_native_module(runtime, &def);
```

## Workers

Worker child runtimes:

1. Auto-install the same internal modules as the root (`console`, …).
2. Inherit the parent’s external module registrations.
3. Keep a **separate** exports cache, so the first `loadNativeModule` in a
   worker runs populate + bootstrap on that worker’s heap.

Register external modules on the parent before creating workers that need them.

## Ownership checklist

- Release host-function values after attaching them to `internals`.
- Keep `user_data` alive until `finalize` (or until runtime destroy if
  `finalize` is NULL and nothing else owns it).
- Do not assume bootstrap source or `name` pointers outlive
  `qjsi_runtime_register_native_module`; QJSI copies both strings.
- Destroy the runtime only after outstanding host work that touches it is done.
- Call `qjsi_native_module_release` when finished with a high-level module
  handle (the registration keeps its own reference until replaced or the
  runtime is destroyed).

## When to use something else

- **Timers / microtasks / Worker** — already installed from C; no module needed.
- **ES `import`** — separate loader design; native modules are not ES modules.
- **Custom bootstrap** — only when the high-level export/on/emit/call surface is
  not enough.
