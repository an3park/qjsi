# Creating native modules

Native modules are **C-only**. JavaScript loads them with `loadNativeModule(name)`,
which returns a cached exports object filled by a native `populate` callback —
the minimal privileged host API. Ergonomic wrappers belong in importable `.js`
files.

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

Raw `loadNativeModule('sample')` returns host slots plus `__addListener`,
`__removeListener`, `__emitToNative`, and `__exportJs`. Import the wrapper for
the ergonomic surface:

```js
import { loadNativeModuleWrapped } from '../../modules/native-module/native-module.js';

const sample = loadNativeModuleWrapped('sample');
sample.platform;
sample.log('ready');
await sample.load('/x');

sample.export('validate', (n) => n > 0);
sample.export('fetch', async () => 'ok');

sample.addListener('progress', (p) => { /* ... */ });
sample.removeListener('progress', handler);
sample.emit('tap', { x: 1 });
```

| Capability | Native | JavaScript (via wrapper) |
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
`emit` / `call` — same semantics; wrap in JS when you need `addListener` /
`export`.

## Custom populate (low-level)

For a minimal host surface without the bidirectional helpers, register a
`qjsi_native_module_def_t` whose `populate` fills the exports object directly:

```c
static qjsi_status_t fs_populate(
    qjsi_runtime_t *runtime,
    qjsi_value_t *exports,
    void *user_data) {
    (void)user_data;
    qjsi_value_t *read_file = NULL;
    qjsi_status_t status = qjsi_new_host_function(
        runtime, "readFile", 1, fs_read_file, NULL, NULL, &read_file);
    if (status != QJSI_OK) {
        return status;
    }
    status = qjsi_set_property(exports, "readFile", read_file);
    qjsi_value_release(read_file);
    return status;
}

qjsi_native_module_def_t def = {
    .name = "fs",
    .populate = fs_populate,
};
qjsi_runtime_register_native_module(runtime, &def);
```

`loadNativeModule('fs')` returns `{ readFile }`. Optional `.js` wrappers can
build a richer API on top.

Activation can also be driven from C with `qjsi_runtime_load_native_module`.

## Console plugin

Console is an optional in-tree plugin (`modules/console/`), not part of libqjsi.

```c
#include "qjsi/qjsi.h"
#include "qjsi_console.h"
qjsi_native_modules_install(runtime);  /* globalThis.loadNativeModule */
qjsi_console_install(runtime);         /* registers only */
```

Native half: `loadNativeModule('console')` → `{ write(fd, text) }`
(`1` = stdout, `2` = stderr).

JS half — import when you want `log` / `warn` / `error`:

```js
import console from '../../modules/console/console.js';
console.log('hello');
```

The CLI calls `qjsi_native_modules_install` and `qjsi_console_install` after
runtime create. JS wrappers are loaded only through explicit ES imports.

## Workers

Worker child runtimes:

1. If the parent installed `loadNativeModule`, the child gets the same install.
2. Inherit the parent’s native module registrations (names already present are
   skipped).
3. Keep a **separate** exports cache, so the first `loadNativeModule` in a
   worker runs populate on that worker’s heap.

Register modules on the parent before creating workers that need them. JS
wrappers must be imported again in worker scripts if needed.

## Ownership checklist

- Release host-function values after attaching them to `exports`.
- Keep `user_data` alive until `finalize` (or until runtime destroy if
  `finalize` is NULL and nothing else owns it).
- Do not assume `name` pointers outlive
  `qjsi_runtime_register_native_module`; QJSI copies the name string.
- Destroy the runtime only after outstanding host work that touches it is done.
- Call `qjsi_native_module_release` when finished with a high-level module
  handle (the registration keeps its own reference until replaced or the
  runtime is destroyed).

## When to use something else

- **Timers / microtasks / Worker** — already installed from C; no module needed.
- **ES `import`** — separate loader design; native modules are not ES modules.
  Put JS wrappers in `.js` files and import them through `load_module`.
