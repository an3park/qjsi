# QJSI

QJSI is a small, standalone JavaScript runtime for iOS, Android, Linux, and
macOS. It embeds
[QuickJS-NG 0.15.1](https://github.com/quickjs-ng/quickjs/releases/tag/v0.15.1)
behind a stable C API inspired by React Native JSI, without depending on React
Native or C++.

## Features

- Root runtime execution on the iOS/Android UI thread by default
- Isolated dedicated-thread runtimes through `new Worker("script.js")`
- ES module `import` / `import()` via an embedder `load_module` callback
- Synchronous evaluation and native task dispatch
- Reference-counted values, host functions, and host objects
- Promises, `queueMicrotask`, `setTimeout`, and `setInterval`
- Linux/macOS `qjsi` CLI with filesystem module and worker loading
- Optional console plugin (`qjsi_console_install`) + embedder native modules via
  `qjsi_native_modules_install` / `loadNativeModule`; JS wrappers in importable
  `.js` files
- iOS 13+ XCFramework with a Swift wrapper
- Android API 24+ AAR with a Kotlin/JNI wrapper
- `arm64` iOS devices, `arm64`/`x86_64` simulators, and Android
  `arm64-v8a`/`x86_64`

Networking and general filesystem JavaScript APIs are intentionally deferred.
Module and worker sources are supplied by the embedder: the CLI reads files from
disk, while mobile apps typically resolve names to bundled or fetched source.

## Build the portable core

```sh
git submodule update --init --recursive
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The public C header is [`core/include/qjsi/qjsi.h`](core/include/qjsi/qjsi.h).
The default C runtime is owned by its creating thread. That thread must pump
asynchronous work with `qjsi_runtime_pump`; iOS and Android wrappers do this
automatically on their main event loops. Dedicated runtimes remain available
through `QJSI_THREADING_DEDICATED`. On Linux and macOS the build also produces
the `qjsi` CLI when `QJSI_BUILD_CLI` is on (the default for desktop UNIX hosts).

## Linux and macOS CLI

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel --target qjsi_cli
./build/cli/qjsi samples/cli/main.js
./build/cli/qjsi -e 'import c from "./modules/console/console.js"; c.log(1 + 1)'
```

The CLI evaluates the entry file as an ES module, resolves `import` and
`new Worker("./file.js")` from the filesystem, installs `loadNativeModule` and
the console plugin, and does not evaluate any `.js` wrappers from C — import
them explicitly.

## iOS

On macOS with Xcode installed:

```sh
./scripts/build-xcframework.sh
(cd ios && xcodebuild -scheme QJSI \
  -destination "generic/platform=iOS Simulator" build)
```

This creates `ios/Artifacts/QJSI.xcframework`. Add the local `ios` Swift
package to an application and import `QJSI`.

```swift
let runtime = try QJSIRuntime(
    workerScriptResolver: { name, resolve, reject in
        if name == "double.js" {
            resolve("onmessage = e => postMessage(e.data * 2)")
        } else if let url = URL(string: name), url.scheme == "https" {
            URLSession.shared.dataTask(with: url) { data, _, error in
                if let data, let source = String(data: data, encoding: .utf8) {
                    resolve(source)
                } else {
                    reject(error ?? QJSIWorkerScriptError("fetch failed"))
                }
            }.resume()
        } else {
            reject(QJSIWorkerScriptError("unknown worker"))
        }
    }
)
try runtime.createNativeModule("sample").export("log") { values in
    print(try values[0].string())
    return nil
}
let answer = try runtime.evaluate(
    "const { log } = loadNativeModule('sample'); log('ready'); 6 * 7"
)
print(try answer.number())
```

## Android

Use JDK 17+, Android SDK 36, NDK `28.2.13676358`, CMake 3.22.1, and Gradle
9.5.0:

```sh
gradle -p android :qjsi:assembleRelease :sample:assembleDebug
```

The AAR is written to
`android/qjsi/build/outputs/aar/qjsi-release.aar`.

```kotlin
QJSIRuntime(
    workerScriptResolver = { name, resolve, reject ->
        if (name == "double.js") {
            resolve("onmessage = e => postMessage(e.data * 2)")
        } else {
            reject("unknown worker")
        }
    },
).use { runtime ->
    val sample = runtime.createNativeModule("sample")
    sample.export("log") { message ->
        println(message)
        null
    }
    println(runtime.evaluate("const { log } = loadNativeModule('sample'); log('ready'); 6 * 7"))
}
```

See [the architecture guide](docs/architecture.md) for threading and ownership,
[the API guide](docs/api.md) for embedding details, and
[Creating native modules](docs/native-modules.md) for external module plugins.
