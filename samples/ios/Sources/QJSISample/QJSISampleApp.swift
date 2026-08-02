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
    @State private var output = "Starting QJSI…"
    private let runtime: QJSIRuntime?

    init() {
        runtime = try? QJSIRuntime { specifier in
            specifier == "worker.js"
                ? "onmessage = event => postMessage(event.data * 2);"
                : nil
        }
    }

    var body: some View {
        Text(output)
            .padding()
            .task {
                guard let runtime else {
                    output = "Could not start QJSI"
                    return
                }
                do {
                    try runtime.installFunction("nativeLog", argumentCount: 1) {
                        values in
                        let message = try values.first?.string() ?? "undefined"
                        output = message
                        return nil
                    }
                    let result = try runtime.evaluate("""
                        Promise.resolve().then(() => nativeLog("promise ready"));
                        setTimeout(() => nativeLog("timer ready"), 25);
                        const worker = new Worker("worker.js");
                        worker.onmessage = event => nativeLog("worker: " + event.data);
                        worker.postMessage(21);
                        6 * 7
                        """)
                    output = "Synchronous result: \(try result.number())"
                } catch {
                    output = String(describing: error)
                }
            }
    }
}
