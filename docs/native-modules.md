# Creating native modules

QJSI separates privileged native bindings from the public JavaScript API with a
short bootstrap protocol. Use it when a feature needs a JS wrapper around host
functions. Keep pure C installs for APIs that need no JS layer (`setTimeout`,
`queueMicrotask`, `Worker`).

## Internal vs external

| Kind | Who installs | How JS sees it |
| --- | --- | --- |
| Internal (core) | Auto on every runtime create | Globals (`console`) |
| External (embedder) | `qjsi_runtime_register_native_module` | `loadNativeModule('name')` returns exports |

Both use the same install steps. Internal modules set `globalThis` properties.
External modules **must return an exports object** and must not install globals.

## Install protocol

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

## Creating an external module

### 1. Implement privileged host functions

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

    /* Read path under your own policy; example omitted. */
    const char *contents = "";
    qjsi_value_t *result = NULL;
    qjsi_status_t status = qjsi_new_string(runtime, contents, &result);
    qjsi_string_free(path);
    return status == QJSI_OK ? result : NULL;
}
```

### 2. Populate `__qjsi_internals`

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

### 3. Embed the bootstrap script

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

Use the bootstrap to validate arguments, shape a stable public API, and hide
privileged helpers. Prefer thin wrappers over re-implementing logic in C when
JS is enough.

### 4. Register on the runtime

Registration is **per runtime**, on the owner / JS thread (same rules as other
synchronous QJSI APIs).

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

Field notes:

- `name` — string passed to `loadNativeModule(name)`. Must be non-empty.
- `bootstrap_js` — required classic script source (copied by QJSI).
- `user_data` / `finalize` — optional. `finalize` runs on **this** runtime’s
  destroy for modules you registered here. Worker-inherited copies do not call
  `finalize` again.

Re-registering the same name replaces the definition and drops any cached
exports for that name.

### 5. Load from JavaScript

```js
const fs = loadNativeModule('fs');
const text = fs.readFile('/etc/hosts');

loadNativeModule('fs') === fs; // true — cached per runtime
loadNativeModule('missing');   // throws ReferenceError
```

`loadNativeModule`:

- Does **not** set `globalThis.fs` or any other global for the module.
- Returns the same exports object on later calls for that runtime.
- Throws if the name is unregistered or the bootstrap does not return an object.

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

## When to use something else

- **Timers / microtasks / Worker** — already installed from C; no module needed.
- **ES `import`** — separate loader design; native modules are not ES modules.
- **Process-wide plugins via `dlopen`** — not provided; register explicitly per
  runtime with the C API above.
