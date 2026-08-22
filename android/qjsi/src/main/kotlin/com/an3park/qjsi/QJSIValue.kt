package com.an3park.qjsi

import android.os.Looper
import java.io.Closeable

/** JavaScript value kinds exposed through the typed Android bridge. */
public enum class QJSIValueType {
    UNDEFINED,
    NULL,
    BOOL,
    NUMBER,
    STRING,
    OBJECT,
    FUNCTION,
}

/**
 * Owned reference to a JavaScript value.
 *
 * Values belong to a single [QJSIRuntime]. Typed accessors must be used on the
 * Android main thread. Prefer [close] / `use {}` when done; a finalizer releases
 * any handle that escapes without an explicit close.
 *
 * [takeHandle] is safe from any thread so async deferred resolve can run off the
 * main looper as documented for [QJSIAsyncHostFunction].
 */
public class QJSIValue internal constructor(
    private val runtime: QJSIRuntime,
    private var handle: Long,
) : Closeable {
    init {
        require(handle != 0L) { "QJSIValue handle must be non-zero" }
        runtime.track(this)
    }

    public fun type(): QJSIValueType {
        checkMainThread()
        val current = peekHandle()
        check(current != 0L) { "QJSIValue is closed" }
        return TYPE_VALUES[nativeType(current)]
    }

    public fun asBoolean(): Boolean {
        checkMainThread()
        val current = peekHandle()
        check(current != 0L) { "QJSIValue is closed" }
        return nativeToBoolean(current)
    }

    public fun asNumber(): Double {
        checkMainThread()
        val current = peekHandle()
        check(current != 0L) { "QJSIValue is closed" }
        return nativeToNumber(current)
    }

    public fun asString(): String {
        checkMainThread()
        val current = peekHandle()
        check(current != 0L) { "QJSIValue is closed" }
        return nativeToString(current)
    }

    /**
     * Transfers ownership of the native handle to JNI. After this returns the
     * Kotlin wrapper is empty and must not be used.
     *
     * Safe from any thread (required for async deferred resolve).
     */
    @Synchronized
    public fun takeHandle(): Long {
        val transferred = handle
        handle = 0L
        return transferred
    }

    @Synchronized
    internal fun peekHandle(): Long = handle

    @Synchronized
    internal fun invalidate() {
        if (handle != 0L) {
            nativeRelease(handle)
            handle = 0L
        }
    }

    @Synchronized
    override fun close() {
        if (handle == 0L) {
            return
        }
        val transferred = handle
        handle = 0L
        runtime.releaseNativeHandle(transferred)
    }

    @Suppress("deprecation")
    protected fun finalize() {
        val transferred: Long
        synchronized(this) {
            transferred = handle
            handle = 0L
        }
        if (transferred != 0L) {
            runtime.releaseNativeHandle(transferred)
        }
    }

    private fun checkMainThread() {
        check(Looper.myLooper() == Looper.getMainLooper()) {
            "QJSIValue must be used on the Android main thread"
        }
    }

    internal companion object {
        private val TYPE_VALUES = QJSIValueType.entries.toTypedArray()

        init {
            System.loadLibrary("qjsi_jni")
        }

        @JvmStatic
        internal fun releaseHandle(handle: Long) {
            if (handle != 0L) {
                nativeRelease(handle)
            }
        }

        @JvmStatic
        private external fun nativeType(handle: Long): Int

        @JvmStatic
        private external fun nativeToBoolean(handle: Long): Boolean

        @JvmStatic
        private external fun nativeToNumber(handle: Long): Double

        @JvmStatic
        private external fun nativeToString(handle: Long): String

        @JvmStatic
        private external fun nativeRelease(handle: Long)
    }
}
