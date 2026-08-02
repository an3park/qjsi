# QJSI

QJSI is a small, standalone JavaScript runtime for iOS and Android. It embeds
[QuickJS-NG 0.15.1](https://github.com/quickjs-ng/quickjs/releases/tag/v0.15.1)
behind a stable C API inspired by React Native JSI, without depending on React
Native or C++.

## Features

- One dedicated JavaScript/event-loop thread per runtime
- Synchronous evaluation and native task dispatch
- Reference-counted values, host functions, and host objects
- Promises, `queueMicrotask`, `setTimeout`, and `setInterval`
- ES modules with an embedder-provided loader (no built-in filesystem I/O)
- iOS 13+ XCFramework with a Swift wrapper
- Android API 24+ AAR with a Kotlin/JNI wrapper
- `arm64` iOS devices, `arm64`/`x86_64` simulators, and Android
  `arm64-v8a`/`x86_64`

Networking and filesystem APIs are intentionally deferred. Module source is
supplied by the host through `qjsi_runtime_set_module_loader`.

## Build the portable core

```sh
git submodule update --init --recursive
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The public C header is [`core/include/qjsi/qjsi.h`](core/include/qjsi/qjsi.h).
All calls are marshalled to the runtime's JS thread. Host callbacks already run
on that thread and may call the API directly.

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
let runtime = try QJSIRuntime()
try runtime.installFunction("nativeLog") { values in
    print(try values[0].string())
    return nil
}
let answer = try runtime.evaluate("nativeLog('ready'); 6 * 7")
print(try answer.number())

try runtime.setModuleLoader { name in
    ["math.js": "export const answer = 40;"][name]
}
let module = try runtime.evaluateModule(
    "import { answer } from 'math.js'; export default answer + 2;"
)
print(try module.property("default").number())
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
QJSIRuntime().use { runtime ->
    runtime.installFunction("nativeLog") { message ->
        println(message)
        null
    }
    println(runtime.evaluate("nativeLog('ready'); 6 * 7"))

    runtime.setModuleLoader { name ->
        mapOf("math.js" to "export const answer = 40;")[name]
    }
    println(
        runtime.evaluateModule(
            "import { answer } from 'math.js'; export default answer + 2;"
        )
    )
}
```

See [the architecture guide](docs/architecture.md) for threading and ownership,
and [the API guide](docs/api.md) for embedding details.
