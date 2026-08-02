# Architecture

## Layers

QJSI has three layers:

1. `core` owns QuickJS-NG and exposes only `qjsi_*` C symbols.
2. The iOS distribution combines the QJSI and QuickJS static archives into an
   XCFramework. `CQJSI` exposes the C module and `QJSI` is its Swift wrapper.
3. The Android distribution links the core into `libqjsi_jni.so` and packages
   Kotlin classes and the two supported native ABIs in an AAR.

QuickJS headers and values never appear in the public ABI.

## Threading

Creating a runtime starts one dedicated pthread. That thread creates and owns
the `JSRuntime`, `JSContext`, timer queue, and pending-job queue. Public
synchronous operations enqueue a stack-scoped command and wait for completion.
`qjsi_runtime_post` enqueues an asynchronous native task.

Host functions and host-object accessors execute on the JS thread. Calling QJSI
from those callbacks executes directly rather than dispatching recursively.
Callers must not destroy a runtime from one of its callbacks. Destruction must
also not race another API call.

Android host callbacks attach the JS thread to the JVM for the duration of each
call. UI work must be dispatched to the Android main thread. Swift callbacks
likewise execute on the JS thread and must use `MainActor` for UI updates.

## Event loop

After every native task or due timer, QJSI repeatedly calls
`JS_ExecutePendingJob` until QuickJS has no pending promise jobs. Timers use a
monotonic clock and a deadline-ordered linked list. The runtime condition
variable sleeps until either a native task arrives or the earliest timer is
due.

The ordering for one turn is:

1. Run one native task, if present.
2. Run all currently due timers.
3. Drain promise and `queueMicrotask` jobs.
4. Sleep until new work or the next timer deadline.

`setInterval(..., 0)` is clamped to one millisecond to prevent a permanent busy
loop.

## Ownership

`qjsi_value_t` is an opaque, reference-counted wrapper around a QuickJS value.
New values are returned with one reference. Retain them for every additional
owner and release all values before destroying their runtime.

Arguments passed to host callbacks are borrowed for the callback duration.
A callback return transfers one owned reference to QJSI; retain a borrowed
argument before returning it. Host function and host object user data is
released by its finalizer when the JavaScript object is collected.

## Shutdown

`qjsi_runtime_destroy` wakes and joins the JS thread, rejects queued synchronous
work, clears timers, destroys the context, and finally destroys the runtime.
Platform wrappers provide deterministic `close` methods and fallback cleanup in
deinitializers.

## Deferred capabilities

Version 0.1 does not expose networking or filesystem primitives. ES modules are
supported through an embedder-provided loader: QJSI never reads module files
itself. Those I/O capabilities require an embedder-defined policy and
asynchronous integration, and will be designed separately.
