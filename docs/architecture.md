# Architecture

## Layers

QJSI has four layers:

1. `core` owns QuickJS-NG and exposes only `qjsi_*` C symbols.
2. The Linux/macOS CLI (`cli/`) links the core, reads modules from disk, and
   pumps the current-thread event loop.
3. The iOS distribution combines the QJSI and QuickJS static archives into an
   XCFramework. `CQJSI` exposes the C module and `QJSI` is its Swift wrapper.
4. The Android distribution links the core into `libqjsi_jni.so` and packages
   Kotlin classes and the two supported native ABIs in an AAR.

QuickJS headers and values never appear in the public ABI.

## Threading

By default, creating a runtime creates and owns its `JSRuntime`, `JSContext`,
timer queue, and pending-job queue on the calling thread. Synchronous calls
from another thread fail with `QJSI_ERROR_WRONG_THREAD`; `qjsi_runtime_post`
remains thread-safe. `QJSI_THREADING_DEDICATED` instead starts a pthread and
marshals synchronous operations to it.

Host functions and host-object accessors execute on the JS thread. Calling QJSI
from those callbacks executes directly rather than dispatching recursively.
Callers must not destroy a runtime from one of its callbacks. Destruction must
also not race another API call.

The Android and Swift wrappers require root runtimes to be created, used, and
closed on their UI thread. Host callbacks therefore run on that thread. Worker
host callbacks run on their worker's dedicated thread. The CLI uses
current-thread mode with a self-pipe wake hook.

## Event loop

After every native task or due timer, QJSI repeatedly calls
`JS_ExecutePendingJob` until QuickJS has no pending promise jobs. Timers use a
monotonic clock and a deadline-ordered linked list. The runtime condition
variable sleeps until either a native task arrives or the earliest timer is
due in dedicated mode. Current-thread mode invokes the configured wake hook;
the embedder calls `qjsi_runtime_pump` at the requested time. Mobile wrappers
integrate that hook with the main looper/dispatch queue.

The ordering for one turn is:

1. Run one native task, if present.
2. Run all currently due timers.
3. Drain promise and `queueMicrotask` jobs.
4. Sleep until new work or the next timer deadline.

`setInterval(..., 0)` is clamped to one millisecond to prevent a permanent busy
loop.

## Modules

When `load_module` is configured, QJSI installs a QuickJS module loader. Static
`import`, dynamic `import()`, and `qjsi_eval_module` all resolve through that
callback. Relative specifiers are normalized by QuickJS against the importing
module path. The loader sets `import.meta.url` and `import.meta.main`. QJSI does
not link `quickjs-libc`; filesystem or network policy stays with the embedder
(the CLI reads files; mobile apps typically map names to bundled source).

## Workers

Each `Worker` owns a separate dedicated-thread QJSI runtime and QuickJS heap.
`new Worker("name.js")` returns immediately.

- With `load_module`, the specifier loads as an ES module so the worker can
  `import` dependencies.
- Otherwise `resolve_worker_script` supplies classic-script source and may
  complete later from any thread.

Failures are delivered through `Worker.onerror`. Messages cross runtime
boundaries as serialized data and are delivered as event-loop tasks; QuickJS
values are never shared. Parent-to-worker messages posted before the script
resolves are queued until the worker starts.

The supported worker surface is `postMessage`, `onmessage`, `onerror`,
`terminate`, and worker-global `self`, `postMessage`, `onmessage`, and `close`.
Messages support null, booleans, finite numbers, strings, arrays, and plain
objects. Cycles and other object types are rejected. Workers form an ownership
tree, so parent shutdown recursively stops and joins descendants.

## Ownership

`qjsi_value_t` is an opaque, reference-counted wrapper around a QuickJS value.
New values are returned with one reference. Retain them for every additional
owner and release all values before destroying their runtime.

Arguments passed to host callbacks are borrowed for the callback duration.
A callback return transfers one owned reference to QJSI; retain a borrowed
argument before returning it. Host function and host object user data is
released by its finalizer when the JavaScript object is collected.

## Shutdown

`qjsi_runtime_destroy` tears down current-thread runtimes inline. For dedicated
runtimes it wakes and joins the thread. Both paths reject queued work,
recursively stop workers, clear timers, destroy the context, and finally
destroy the runtime.
Platform wrappers provide deterministic `close` methods and fallback cleanup in
deinitializers.

## Native modules

QJSI installs some APIs directly from C when no JavaScript wrapper is needed
(`setTimeout`, `queueMicrotask`, `Worker`). `loadNativeModule` is opt-in:
call `qjsi_native_modules_install` after create (CLI, iOS, and Android
wrappers do this). That installs the global only; it does not load `.js`
wrappers.

Native modules are **C-only**: register a `qjsi_native_module_def_t` (or use
`qjsi_native_module_create`), then activate with `loadNativeModule(name)` /
`qjsi_runtime_load_native_module`. Populate fills a cached exports object with
the minimal host API. Ergonomic surfaces live in importable `.js` files (for
example `modules/console/console.js` and
`modules/native-module/native-module.js`).

Console is an optional in-tree plugin (`qjsi_console_install`), not built into
core. Worker children that inherit from a parent with `loadNativeModule`
installed get the same install, inherit the parent's registration table, and
keep a separate exports cache. See [Creating native modules](native-modules.md).

## Deferred capabilities

Version 0.1 does not expose networking or general filesystem primitives to
JavaScript. ES module loading is available through the embedder `load_module`
hook; external native modules can supply richer I/O later under embedder
policy. `URL` and `fetch` are planned as future plugins using the same
native-module + optional `.js` wrapper pattern.
