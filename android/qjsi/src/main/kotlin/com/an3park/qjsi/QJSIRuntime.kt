package com.an3park.qjsi

import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import java.io.Closeable
import java.lang.ref.WeakReference
import kotlin.jvm.JvmStatic
import kotlin.math.max

public fun interface QJSIHostFunction {
    /**
     * Called on the runtime's JavaScript thread with owned argument values.
     * Returning null produces JavaScript undefined.
     */
    public fun invoke(args: Array<QJSIValue>): QJSIValue?
}

public fun interface QJSIAsyncHostFunction {
    /**
     * Called on the runtime's JavaScript thread. Call [resolve] or [reject]
     * exactly once, synchronously or later from any thread.
     */
    public fun invoke(
        args: Array<QJSIValue>,
        resolve: (QJSIValue?) -> Unit,
        reject: (String) -> Unit,
    )
}

public fun interface QJSIEventListener {
    /** Called on the runtime's JavaScript thread when JS emits [payload]. */
    public fun onEvent(payload: QJSIValue?)
}

public fun interface QJSIAsyncResultCallback {
    /** [error] is null on success. */
    public fun onResult(value: QJSIValue?, error: String?)
}

public fun interface QJSIWorkerScriptResolver {
    /**
     * Starts resolving [specifier] to classic JavaScript source.
     *
     * Call [resolve] or [reject] exactly once. You may call either
     * synchronously or later from any thread. `new Worker(...)` returns
     * immediately; failures are delivered to `Worker.onerror`. This callback
     * may run on a dedicated worker thread for nested workers.
     */
    public fun resolve(
        specifier: String,
        resolve: (String) -> Unit,
        reject: (String) -> Unit,
    )
}

public class QJSIException(message: String) : RuntimeException(message)

public class QJSINativeModule internal constructor(
    private val runtime: QJSIRuntime,
    private val runtimeHandle: Long,
    private var handle: Long,
) : Closeable {
    @Synchronized
    public fun export(name: String, value: QJSIValue) {
        checkMainThread()
        checkOpen()
        nativeExportValue(runtimeHandle, handle, name, value.peekHandle())
    }

    /** Convenience overload that exports a JavaScript string constant. */
    @Synchronized
    public fun export(name: String, value: String) {
        runtime.string(value).use { export(name, it) }
    }

    @Synchronized
    public fun export(name: String, callback: QJSIHostFunction) {
        checkMainThread()
        checkOpen()
        nativeExportFunction(runtimeHandle, handle, name, callback)
    }

    @Synchronized
    public fun exportAsync(name: String, callback: QJSIAsyncHostFunction) {
        checkMainThread()
        checkOpen()
        nativeExportAsync(runtimeHandle, handle, name, callback)
    }

    @Synchronized
    public fun on(event: String, listener: QJSIEventListener) {
        checkMainThread()
        checkOpen()
        nativeOn(runtimeHandle, handle, event, listener)
    }

    @Synchronized
    public fun emit(event: String, payload: QJSIValue? = null) {
        checkMainThread()
        checkOpen()
        nativeEmit(
            runtimeHandle,
            handle,
            event,
            payload?.peekHandle() ?: 0L,
        )
    }

    @Synchronized
    public fun call(name: String, vararg arguments: QJSIValue): QJSIValue? {
        checkMainThread()
        checkOpen()
        val handles = LongArray(arguments.size) { index ->
            arguments[index].peekHandle()
        }
        val resultHandle = nativeCall(runtimeHandle, handle, name, handles)
        return if (resultHandle == 0L) null else QJSIValue(runtime, resultHandle)
    }

    @Synchronized
    public fun callAsync(
        name: String,
        callback: QJSIAsyncResultCallback,
        vararg arguments: QJSIValue,
    ) {
        checkMainThread()
        checkOpen()
        val handles = LongArray(arguments.size) { index ->
            arguments[index].peekHandle()
        }
        nativeCallAsync(runtimeHandle, handle, name, handles, callback)
    }

    @Synchronized
    override fun close() {
        checkMainThread()
        if (handle != 0L) {
            nativeRelease(handle)
            handle = 0L
        }
    }

    private fun checkOpen() {
        check(handle != 0L) { "QJSI native module is closed" }
    }

    private fun checkMainThread() {
        check(Looper.myLooper() == Looper.getMainLooper()) {
            "QJSINativeModule must be used on the Android main thread"
        }
    }

    private external fun nativeExportValue(
        runtimeHandle: Long,
        handle: Long,
        name: String,
        valueHandle: Long,
    )
    private external fun nativeExportFunction(
        runtimeHandle: Long,
        handle: Long,
        name: String,
        callback: QJSIHostFunction,
    )
    private external fun nativeExportAsync(
        runtimeHandle: Long,
        handle: Long,
        name: String,
        callback: QJSIAsyncHostFunction,
    )
    private external fun nativeOn(
        runtimeHandle: Long,
        handle: Long,
        event: String,
        listener: QJSIEventListener,
    )
    private external fun nativeEmit(
        runtimeHandle: Long,
        handle: Long,
        event: String,
        payloadHandle: Long,
    )
    private external fun nativeCall(
        runtimeHandle: Long,
        handle: Long,
        name: String,
        argumentHandles: LongArray,
    ): Long
    private external fun nativeCallAsync(
        runtimeHandle: Long,
        handle: Long,
        name: String,
        argumentHandles: LongArray,
        callback: QJSIAsyncResultCallback,
    )
    private external fun nativeRelease(handle: Long)

    public companion object {
        init {
            System.loadLibrary("qjsi_jni")
        }

        @JvmStatic
        public fun nativeDeferredResolveProxy(
            proxyHandle: Long,
        ): (QJSIValue?) -> Unit = { value ->
            nativeDeferredResolve(proxyHandle, value?.takeHandle() ?: 0L)
        }

        @JvmStatic
        public fun nativeDeferredRejectProxy(
            proxyHandle: Long,
        ): (String) -> Unit = { message ->
            nativeDeferredReject(proxyHandle, message)
        }

        @JvmStatic
        private external fun nativeDeferredResolve(
            proxyHandle: Long,
            valueHandle: Long,
        )

        @JvmStatic
        private external fun nativeDeferredReject(
            proxyHandle: Long,
            message: String?,
        )
    }
}

public class QJSIRuntime(
    private val workerScriptResolver: QJSIWorkerScriptResolver? = null,
) : Closeable {
    private val mainHandler = Handler(Looper.getMainLooper())
    private var scheduledAt: Long = Long.MAX_VALUE
    private var handle: Long = 0L
    private val trackedValues = ArrayList<WeakReference<QJSIValue>>()
    private val pumpRunnable = Runnable {
        scheduledAt = Long.MAX_VALUE
        if (handle != 0L) {
            nativePump(handle)
        }
    }

    init {
        checkMainThread()
        handle = nativeCreate()
    }

    @Synchronized
    public fun evaluate(
        source: String,
        filename: String = "<kotlin>",
    ): QJSIValue {
        checkMainThread()
        checkOpen()
        val valueHandle = nativeEvaluate(handle, source, filename)
        return QJSIValue(this, valueHandle)
    }

    @Synchronized
    public fun bool(value: Boolean): QJSIValue {
        checkMainThread()
        checkOpen()
        return QJSIValue(this, nativeNewBool(handle, value))
    }

    @Synchronized
    public fun number(value: Double): QJSIValue {
        checkMainThread()
        checkOpen()
        return QJSIValue(this, nativeNewNumber(handle, value))
    }

    @Synchronized
    public fun string(value: String): QJSIValue {
        checkMainThread()
        checkOpen()
        return QJSIValue(this, nativeNewString(handle, value))
    }

    @Synchronized
    public fun createNativeModule(name: String): QJSINativeModule {
        checkMainThread()
        checkOpen()
        return QJSINativeModule(this, handle, nativeCreateModule(handle, name))
    }

    @Synchronized
    override fun close() {
        checkMainThread()
        if (handle != 0L) {
            mainHandler.removeCallbacks(pumpRunnable)
            scheduledAt = Long.MAX_VALUE
            for (ref in trackedValues) {
                ref.get()?.invalidate()
            }
            trackedValues.clear()
            nativeDestroy(handle)
            handle = 0L
        }
    }

    internal fun track(value: QJSIValue) {
        trackedValues.removeAll { it.get() == null }
        trackedValues.add(WeakReference(value))
    }

    /**
     * Releases a native value handle on the main looper. No-ops if the runtime
     * is already closed (destruction owns remaining heap cleanup).
     */
    internal fun releaseNativeHandle(valueHandle: Long) {
        if (valueHandle == 0L) {
            return
        }
        val release = Runnable {
            if (handle != 0L) {
                QJSIValue.releaseHandle(valueHandle)
            }
        }
        if (Looper.myLooper() == Looper.getMainLooper()) {
            release.run()
        } else {
            mainHandler.post(release)
        }
    }

    /**
     * Builds owned [QJSIValue] wrappers for JNI-retained argument handles.
     * Called from native host callbacks on the JavaScript thread.
     */
    @Suppress("unused")
    private fun wrapValues(handles: LongArray): Array<QJSIValue> {
        return Array(handles.size) { index ->
            QJSIValue(this, handles[index])
        }
    }

    /**
     * Builds an owned [QJSIValue] for a JNI-retained handle, or null when the
     * handle is zero.
     */
    @Suppress("unused")
    private fun wrapValue(valueHandle: Long): QJSIValue? {
        if (valueHandle == 0L) {
            return null
        }
        return QJSIValue(this, valueHandle)
    }

    private fun checkOpen() {
        check(handle != 0L) { "QJSI runtime is closed" }
    }

    private fun checkMainThread() {
        check(Looper.myLooper() == Looper.getMainLooper()) {
            "QJSIRuntime must be used on the Android main thread"
        }
    }

    @Suppress("unused")
    private fun scheduleNativePump(delayMs: Long) {
        val now = SystemClock.uptimeMillis()
        val clampedDelay = delayMs.coerceAtLeast(0L).coerceAtMost(Long.MAX_VALUE - now)
        val requestedAt = now + clampedDelay
        mainHandler.post {
            if (handle == 0L) return@post
            if (requestedAt >= scheduledAt) return@post
            mainHandler.removeCallbacks(pumpRunnable)
            scheduledAt = requestedAt
            mainHandler.postDelayed(
                pumpRunnable,
                max(requestedAt - SystemClock.uptimeMillis(), 0L),
            )
        }
    }

    @Suppress("unused")
    private fun resolveWorkerScript(specifier: String, requestHandle: Long) {
        val resolver = workerScriptResolver
        if (resolver == null) {
            nativeCompleteWorkerScript(requestHandle, null, "no Worker script resolver is configured")
            return
        }
        resolver.resolve(
            specifier,
            { source ->
                nativeCompleteWorkerScript(requestHandle, source, null)
            },
            { message ->
                nativeCompleteWorkerScript(requestHandle, null, message)
            },
        )
    }

    private external fun nativeCreate(): Long
    private external fun nativeDestroy(handle: Long)
    private external fun nativePump(handle: Long)
    private external fun nativeEvaluate(
        handle: Long,
        source: String,
        filename: String,
    ): Long
    private external fun nativeNewBool(handle: Long, value: Boolean): Long
    private external fun nativeNewNumber(handle: Long, value: Double): Long
    private external fun nativeNewString(handle: Long, value: String): Long
    private external fun nativeCreateModule(handle: Long, name: String): Long
    private external fun nativeCompleteWorkerScript(
        requestHandle: Long,
        source: String?,
        errorMessage: String?,
    )

    private companion object {
        init {
            System.loadLibrary("qjsi_jni")
        }
    }
}
