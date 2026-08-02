package com.an3park.qjsi

import java.io.Closeable

public fun interface QJSIHostFunction {
    /**
     * Called on the runtime's JavaScript thread. The first JavaScript argument
     * is converted to a string. Returning null produces JavaScript undefined.
     */
    public fun invoke(argument: String?): String?
}

public fun interface QJSIModuleLoader {
    /**
     * Called on the runtime's JavaScript thread to resolve module source.
     * Return null when the module cannot be found.
     */
    public fun load(moduleName: String): String?
}

public class QJSIException(message: String) : RuntimeException(message)

public class QJSIRuntime : Closeable {
    private var handle: Long = nativeCreate()

    @Synchronized
    public fun evaluate(
        source: String,
        filename: String = "<kotlin>",
    ): String {
        checkOpen()
        return nativeEvaluate(handle, source, filename)
    }

    @Synchronized
    public fun evaluateModule(
        source: String,
        filename: String = "<kotlin>",
    ): String {
        checkOpen()
        return nativeEvaluateModule(handle, source, filename)
    }

    @Synchronized
    public fun setModuleLoader(loader: QJSIModuleLoader?) {
        checkOpen()
        nativeSetModuleLoader(handle, loader)
    }

    @Synchronized
    public fun installFunction(name: String, callback: QJSIHostFunction) {
        checkOpen()
        nativeInstallFunction(handle, name, callback)
    }

    @Synchronized
    override fun close() {
        if (handle != 0L) {
            nativeDestroy(handle)
            handle = 0L
        }
    }

    private fun checkOpen() {
        check(handle != 0L) { "QJSI runtime is closed" }
    }

    private external fun nativeCreate(): Long
    private external fun nativeDestroy(handle: Long)
    private external fun nativeEvaluate(
        handle: Long,
        source: String,
        filename: String,
    ): String
    private external fun nativeEvaluateModule(
        handle: Long,
        source: String,
        filename: String,
    ): String
    private external fun nativeSetModuleLoader(
        handle: Long,
        loader: QJSIModuleLoader?,
    )
    private external fun nativeInstallFunction(
        handle: Long,
        name: String,
        callback: QJSIHostFunction,
    )

    private companion object {
        init {
            System.loadLibrary("qjsi_jni")
        }
    }
}
