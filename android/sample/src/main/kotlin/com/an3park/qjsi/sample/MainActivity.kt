package com.an3park.qjsi.sample

import android.app.Activity
import android.os.Bundle
import android.widget.TextView
import com.an3park.qjsi.QJSIRuntime

class MainActivity : Activity() {
    private lateinit var runtime: QJSIRuntime
    private lateinit var output: TextView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        output = TextView(this).apply { text = "Starting QJSI…" }
        setContentView(output)

        runtime = QJSIRuntime(
            workerScriptResolver = { specifier, resolve, reject ->
                if (specifier == "worker.js") {
                    resolve("onmessage = event => postMessage(event.data * 2);")
                } else {
                    reject("unknown worker")
                }
            },
        )
        val sample = runtime.createNativeModule("sample")
        sample.export("log") { args ->
            output.text = args.getOrNull(0)?.asString() ?: "undefined"
            null
        }
        val result = runtime.evaluate(
            """
            const { log } = loadNativeModule('sample');
            Promise.resolve().then(() => log("promise ready"));
            setTimeout(() => log("timer ready"), 25);
            const worker = new Worker("worker.js");
            worker.onmessage = event => log("worker: " + event.data);
            worker.postMessage(21);
            6 * 7
            """.trimIndent(),
            "sample.js",
        )
        output.text = "Synchronous result: ${result.asNumber().toInt()}"
        result.close()
    }

    override fun onDestroy() {
        runtime.close()
        super.onDestroy()
    }
}
