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
 * Values belong to a single [QJSIRuntime] and must be used on the Android main
 * thread. Closing the runtime invalidates outstanding values.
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
        checkOpen()
        return TYPE_VALUES[nativeType(handle)]
    }

    public fun asBoolean(): Boolean {
        checkMainThread()
        checkOpen()
        return nativeToBoolean(handle)
    }

    public fun asNumber(): Double {
        checkMainThread()
        checkOpen()
        return nativeToNumber(handle)
    }

    public fun asString(): String {
        checkMainThread()
        checkOpen()
        return nativeToString(handle)
    }

    /**
     * Transfers ownership of the native handle to JNI. After this returns the
     * Kotlin wrapper is empty and must not be used.
     */
    public fun takeHandle(): Long {
        checkMainThread()
        val transferred = handle
        handle = 0L
        return transferred
    }

    internal fun peekHandle(): Long = handle

    internal fun invalidate() {
        if (handle != 0L) {
            nativeRelease(handle)
            handle = 0L
        }
    }

    @Synchronized
    override fun close() {
        checkMainThread()
        invalidate()
    }

    private fun checkOpen() {
        check(handle != 0L) { "QJSIValue is closed" }
    }

    private fun checkMainThread() {
        check(Looper.myLooper() == Looper.getMainLooper()) {
            "QJSIValue must be used on the Android main thread"
        }
    }

    private companion object {
        private val TYPE_VALUES = QJSIValueType.entries.toTypedArray()

        init {
            System.loadLibrary("qjsi_jni")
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
