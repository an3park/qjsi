package com.an3park.qjsi

import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import java.io.Closeable
import kotlin.math.max

public fun interface QJSIHostFunction {
    /**
     * Called on the runtime's JavaScript thread. The first JavaScript argument
     * is converted to a string. Returning null produces JavaScript undefined.
     */
    public fun invoke(argument: String?): String?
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

public class QJSIRuntime(
    private val workerScriptResolver: QJSIWorkerScriptResolver? = null,
) : Closeable {
    private val mainHandler = Handler(Looper.getMainLooper())
    private var scheduledAt: Long = Long.MAX_VALUE
    private var handle: Long = 0L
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
    ): String {
        checkMainThread()
        checkOpen()
        return nativeEvaluate(handle, source, filename)
    }

    @Synchronized
    public fun installFunction(name: String, callback: QJSIHostFunction) {
        checkMainThread()
        checkOpen()
        nativeInstallFunction(handle, name, callback)
    }

    @Synchronized
    override fun close() {
        checkMainThread()
        if (handle != 0L) {
            mainHandler.removeCallbacks(pumpRunnable)
            scheduledAt = Long.MAX_VALUE
            nativeDestroy(handle)
            handle = 0L
        }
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
    ): String
    private external fun nativeInstallFunction(
        handle: Long,
        name: String,
        callback: QJSIHostFunction,
    )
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
