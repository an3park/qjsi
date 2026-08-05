import SwiftUI
import QJSI

@main
struct QJSISampleApp: App {
    var body: some Scene {
        WindowGroup {
            ContentView()
        }
    }
}

struct ContentView: View {
    @State private var output = "Starting QJSI...\n"
    private let runtime: QJSIRuntime?

    init() {
        runtime = try? QJSIRuntime(
            workerScriptResolver: { specifier, resolve, reject in
                if specifier == "worker.js" {
                    resolve("onmessage = event => postMessage(event.data * 2);")
                } else {
                    reject(QJSIWorkerScriptError("unknown worker"))
                }
            }
        )
    }

    private func addLine(message: String) {
        output += "\(message)\n"
    }

    var body: some View {
        Text(output)
            .padding()
            .task {
                guard let runtime else {
                    addLine(message: "Could not start QJSI")
                    return
                }
                do {
                    let sample = try runtime.createNativeModule("sample")
                    try sample.export("log", argumentCount: 1) { values in
                        let message = try values.first?.string() ?? "undefined"
                        addLine(message: message)
                        return nil
                    }
                    let result = try runtime.evaluate("""
                        const { log } = loadNativeModule('sample');
                        Promise.resolve().then(() => log("promise ready"));
                        setTimeout(() => log("timer ready"), 25);
                        const worker = new Worker("worker.js");
                        worker.onmessage = event => log("worker: " + event.data);
                        worker.postMessage(21);
                        6 * 7
                        """)
                    addLine(message: "Synchronous result: \(try result.number())")
                } catch {
                    addLine(message: String(describing: error))
                }
            }
    }
}
